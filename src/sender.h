/**
 * \file 		sender.h
 * \ingroup 	SENDER
 */

/**
 * \defgroup 	SENDER UDP Sender Package
 * \brief 		UDP Sender Implementing LT Code with RSD
 * \details 	This module implements a multi-channel file transmission system over UDP that
 * 				combines plain transmission, XOR-based redundancy, and Robust Soliton–driven
 * 				erasure coding to improve reliability under packet loss.
 * 
 * 				The file is divided into fixed-size groups and transmitted through three
 * 				parallel streams
 * 
 * 				- Clear channel - sends raw file chunks sequentially
 * 				- XOR channel - sends randomized linear combinations of chunks using a Robust Soliton degree distribution
 * 				- Checksum channel - transmits a global XOR checksum for integrity validation.
 * 
 * 				Packets are serialized into a fixed binary format containing file metadata
 * 				(file ID, size, group number, part index) and payload data.
 * 				The sender uses multithreading to concurrently transmit clear and encoded
 * 				streams, while a final checksum phase is sent after both streams complete.
 * 
 * 				Randomization is provided by a custom RNG to avoid reliance on libc rand().
 * 
 * 				This design is intended for lossy networks where partial recovery is possible
 * 				even when packets are dropped, and where redundancy can be tuned via expected
 * 				loss parameters.
 * 
 * 				References
 * 				- M. Luby, "LT Codes", Proceedings of the 43rd Annual IEEE Symposium on Foundations of Computer Science (FOCS), 2002.
 */
#ifndef _SENDER_BASE_H_
#define _SENDER_BASE_H_

#define _GNU_SOURCE
#include <netinet/in.h>
#include <sys/poll.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netdb.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <pthread.h>
#include <sched.h>
#include <errno.h>
#include <time.h>

#include "rbsoliton.h"
#include "rng.h"

/* Print RSD degree and block indices for each XOR packet */
//#define DEBUG			

/* Print per-packet serialisation and socket configuration details */
//#define DEBUG2		

/* Dry-run mode - skips `sendto()` for local testing without a network */	
//#define MIMICK			

/**
 * \defgroup 	PACKET_FORMAT Packet Format Constants
 * \ingroup 	SENDER
 * \brief 		Fixed-size UDP packet layout for sender/receiver communication.
 * \details		This protocol defines a fixed-length packet format designed to avoid IP
 * 				fragmentation while transmitting file data over UDP. The total packet size
 * 				is constrained to stay below the typical Ethernet MTU (~1500 bytes).
 * 
 * 				The packet structure is composed of a metadata header followed by a data payload
 * 
 * 				- File ID      — 100 bytes (\c FILEIDLEN)
 * 				- File size    — 8 bytes   (\c TOTALLEN)
 * 				- Group number — 4 bytes   (\c GROUPLEN)
 * 				- Part number  — 4 bytes   (\c PARTLEN)
 * 				- Data payload — 1356 bytes (\c DATALEN)
 * 
 * 				This results in a total packet size of
 * 				\c MAXBUFLEN = 1472 bytes
 * 
 * 				The design ensures compatibility with standard Ethernet MTU limits while
 * 				leaving room for lower-layer headers (IP + UDP ≈ 28 bytes).
 * \note 		The payload is padded with zeros if the final chunk is smaller than \c DATALEN.
 * \warning 	Changing these constants may lead to IP fragmentation or reduced network reliability.
 * @{
 */
#define FILEIDLEN 100   /**< File identifier length. */
#define TOTALLEN 8      /**< File size field length. */
#define GROUPLEN 4      /**< Group number field length. */
#define PARTLEN 4       /**< Part number field length. */
#define DATALEN 1356    /**< Payload length. */
#define MAXBUFLEN 1472  /**< Total packet size. */
/** @} */

/**
 * \defgroup 	RSD_PARAMETERS Robust Soliton Constants
 * \ingroup 	SENDER
 * \brief 		File transmission strategy using Robust Soliton–based erasure coding.
 * \details 	File Transmission Protocol with Robust Soliton Distribution
 *				1. The file transmission process is designed around \c GROUPSIZE = 10MB chunks, each treated
 *     			   as an independent erasure-coded block using a Robust Soliton distribution.
 * 
 *				2. Each chunk is divided into \c RBS_K = 7375 source symbols (clear packets) and
 * 	   			   supplemented with additional XOR-encoded packets to improve reliability over
 * 	               lossy UDP channels without retransmission feedback.
 * 
 *				3. The Robust Soliton parameters are chosen based on empirical trade-offs

 * 					- Target failure probability 	
 * 						no resend feeedback, delta should be small \c RBS_DELTA = 0.001
 * 					
 * 					- Spike tuning constant 	
 * 							below 0.05 the spike too narrow and tall, peeling is fragile for this k
 * 							above 0.10 too much overhead as robustness guaranteed by delta
 * 							=> good compromise \c RBS_C = 0.07
 * 
 * 					- Robustness parameter R 
 * 						\f$ R = c \cdot \ln\left(\frac{k}{\delta}\right)\sqrt{k} \f$
 *		  				yielding approximately \f$ \c RBS_R \approx 95 \f$

 * 					- Spike location near degree \f$ d \approx 77 \f$

 *				4. The total number of packets required for successful decoding is estimated as
 *					\f$ N \approx k + \sqrt{k}\,\ln\left(\frac{R}{\delta}\right) \f$
 *					resulting in approximately \c RBS_NEED = 8359 packets per chunk
 *   				(7375 clear + 984 encoded)
 * 
 *				5. To compensate for channel loss, the number of encoded packets is scaled as
 *					\f$ N_{send} = \left\lceil \frac{N_{needed}}{1 - loss} \right\rceil \f$
 *					\par Channel Loss overhead table
 *					| Loss | Needed | Send   | Overhead |
 *					|------|--------|--------|----------|
 *					| 5%   | 1353   | 1425   | 19.32%   |
 *					| 10%  | 1721   | 1913   | 25.93%   |
 *					| 15%  | 2090   | 2459   | 33.34%   |
 *					| 20%  | 2459   | 3074   | 41.68%   |
 *					| 25%  | 2828   | 3771   | 51.13%   |
 *					| 30%  | 3196   | 4566   | 61.91%   |
 *					| 40%  | 3934   | 6557   | 88.91%   |
 *					| 50%  | 4671   | 9342   | 126.67%  |

 * @{
 */
#define GROUPSIZE 10000000		/**< The size of a chunk being processed at a time. */
#define RBS_K 7375				/**< The number of source symbols. */
#define RBS_DELTA 0.001			/**< Target failure probability delta. */
#define RBS_C 0.07				/**< Spike tuning constant C. */
#define RBS_R 77				/**< Robustness parameter R. */
#define RBS_NEED 8359			/**< Total number of packets needed for succesful decoding. */
/** @} */

/**
 * \ingroup 	SENDER
 * \brief 		Internal representation of a file data packet before serialization.
 * \details		This structure stores metadata and payload data used to construct a
 * 				fixed-size UDP packet for transmission in the Robust Soliton–based
 * 				file transfer system.
 * 
 * 				The packet format supports both regular data packets and special control
 * 				packets (e.g., checksum packets).
 * 				\par part_no semantics
 * 
 * 				- \c 0xFFFFFFFF — checksum packet (final integrity verification block)
 * 				- \c 0..N 		— regular data packet index within a group
 * 
 * \note 		This structure is used only internally and must be serialized before
 * 				transmission over the network.
 * \warning 	The \c data pointer must be manually managed and freed after use.
 */
typedef struct {
    char        *file_path; /**< File identifier (basename), truncated to \c FILEIDLEN bytes on serialisation. */
    uint64_t     file_size; /**< Total size of the source file in bytes. */
    uint32_t     group_no;  /**< Index of the 10 MB group this packet belongs to. */
    uint32_t     part_no;   /**< Index of this packet within the group. \c 0xFFFFFFFF for checksum packets. */
    unsigned char *data;    /**< Pointer to \c DATALEN bytes of payload. Caller must \c free() after use. */
} packet_t;

/**
 * \ingroup 	SENDER
 * \brief 		Encapsulates destination socket configuration for UDP transmission.
 * \details		This structure stores all information required to resolve and manage a
 * 				UDP destination endpoint using the system networking API (`getaddrinfo`).
 * 				It is used by the sender to configure and maintain separate communication
 * 				channels (e.g., clear, XOR, and checksum streams).
 * 
 * 				The resolution process populates an address list, from which a valid
 * 				socket endpoint is selected and stored.
 * \note 		This structure is typically initialized via \c get_socket().
 * \warning 	The \c res field must be freed using \c freeaddrinfo() after use.
 */
typedef struct {
    struct addrinfo *dest;  /**< Currently selected resolved address from the \c res list. */
    struct addrinfo *res;   /**< Full linked list returned by \c getaddrinfo(); caller must \c freeaddrinfo(). */
    int    socketfd;        /**< Active UDP socket file descriptor. */
    char   port[13];        /**< Destination port as a null-terminated string. */
    char   IP[20];          /**< Destination IPv4 address as a null-terminated string. */
} destination_sender_t;

/**
 * \ingroup 	SENDER
 * \brief 		Arguments passed to sender threads for file transmission routines.
 * \details 	Encapsulates all parameters required by the sender thread routines
 * 				responsible for transmitting file data over UDP channels.
 * 				Used to pass configuration and runtime metadata into the clear,
 * 				XOR-encoded, and checksum transmission threads.
 * \note 		This structure is shared between threads; it is read-only during execution.
 * \warning 	The \c destination pointer must remain valid for the entire thread lifetime.
 */
typedef struct {
    char          		 *file_path;   /**< Path to the file being transmitted. */
    uint32_t       		 file_size;   /**< Total size of the file in bytes. */
    uint32_t       		 loss;        /**< Estimated channel loss percentage; used to compute redundancy. \c -1 for clear and checksum threads. */
    destination_sender_t *destination; /**< Pointer to the configured UDP destination for this thread's channel. */
} sender_thread_arg_t;

#endif