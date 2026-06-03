/**
 * \file 		receiver.h
 * \ingroup 	RECEIVER
 */

/**
 * \defgroup 	RECEIVER UDP Receiver
 * \brief    	Multi-threaded UDP receiver for LT-coded file transfer.
 * \details		Listens on three consecutive UDP ports and stores incoming packets to disk
 * 				as they arrive, ready for reconstruction by the recovery process.
 *
 * 				Three threads run concurrently, each pinned to a CPU core via
 * 				\ref set_affinity_thread to reduce cache contention:
 * 				- **Clear thread** (core 0): receives the \c RBS_K original source blocks
 *   			  per group, sent once as-is by the sender.
 * 				- **XOR thread** (core 1): receives the RSD-encoded packets, each the XOR
 *   			  of a degree-sampled subset of source blocks.
 * 				- **Checksum thread** (core 1): receives the file-wide XOR-fold checksum
 *   			  and creates the \c inotify marker file that signals transfer completion
 *   			  to the recovery process.
 *
 * 				Each thread dispatches incoming datagrams through a function pointer set
 * 				at startup to one of two storage strategies:
 *
 * 				- **Multi-file mode** (\c storage-mode=0): each group's data is written to
 * 				  its own file, allowing the recovery process to decode and emit groups
 * 				  independently as they complete — suitable for real-time stream decoding.
 * 				- **Single-file mode** (\c storage-mode=1): all groups are written into a
 * 				  single contiguous file at pre-computed offsets — simpler, but decoding
 * 				  can only begin once the entire transfer is complete.
 *
 * 				In both modes a per-slot sentinel file (one byte per packet slot, set to
 * 				\c MAGICNUMBER on first arrival) provides idempotent duplicate suppression:
 * 				a slot is written at most once regardless of how many copies of a packet
 * 				arrive.
 *
 * 				\par Limitations
 * 				- Linux-only: uses \c pthread_setaffinity_np and \c inotify.
 * 				- The receiver threads run infinite loops; graceful shutdown via signal
 * 				  handler is not yet implemented (listed as TODO).
 * 				- The sentinel check-and-mark is not atomic; concurrent duplicate arrivals
 * 				  on the same slot carry a small race risk.
 */
#ifndef _RECEIVER_BASE_H_
#define _RECEIVER_BASE_H_

#define _GNU_SOURCE
#include <netinet/in.h>
#include <errno.h>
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
#include <math.h>

/* Print thread start, checksum arrival, and socket configuration confirmations */
//#define DEBUG
/* Print per-packet storage confirmations and per-slice extraction details */
//#define DEBUG2

/**
 * \defgroup 	PACKET_FORMAT Packet Format Constants
 * \ingroup 	RECEIVER
 * \brief 		Fixed-size UDP packet layout for sender/receiver communication.
 * \details		This protocol defines a fixed-length packet format designed to avoid IP
 * 				fragmentation while transmitting file data over UDP. The total packet size
 * 				is constrained to stay below the typical Ethernet MTU (~1500 bytes).
 * 
 * 				The packet structure is composed of a metadata header followed by a data payload:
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

/* magic number to mark that a slice arrived */
#define MAGICNUMBER 42

/**
 * \defgroup 	RSD_PARAMETERS Robust Soliton Constants
 * \ingroup 	RECEIVER
 * \brief 		File transmission strategy using Robust Soliton–based erasure coding.
 * \details 	File Transmission Protocol with Robust Soliton Distribution
 *				1. The file transmission process is designed around \c GROUPSIZE = 10MB chunks, each treated
 *     			   as an independent erasure-coded block using a Robust Soliton distribution.
 *				2. Each chunk is divided into \c RBS_K = 7375 source symbols (clear packets) and
 * 	   			   supplemented with additional XOR-encoded packets to improve reliability over
 * 	               lossy UDP channels without retransmission feedback.
 *				3. The Robust Soliton parameters are chosen based on empirical trade-offs:
 * 					- Target failure probability: 	
 * 						- no resend feeedback, delta should be small: \c RBS_DELTA = 0.001
 * 					- Spike tuning constant: 		
 * 						- below 0.05 the spike too narrow and tall, peeling is fragile for this k
 * 						- above 0.10 too much overhead as robustness guaranteed by delta
 * 						=> good compromise: \c RBS_C = 0.07
 * 					- Robustness parameter R: 
 * 						\f$ R = c \cdot \ln\left(\frac{k}{\delta}\right)\sqrt{k} \f$
 *		  				yielding approximately: \f$ \c RBS_R \approx 95 \f$
 * 					- spike location near degree: \f$ d \approx 77 \f$
 *				4. The total number of packets required for successful decoding is estimated as:
 *					\f$ N \approx k + \sqrt{k}\,\ln\left(\frac{R}{\delta}\right) \f$
 *					resulting in approximately: \c RBS_NEED = 8359 packets per chunk
 *   				(7375 clear + 984 encoded)
 *				5. To compensate for channel loss, the number of encoded packets is scaled as:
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
#define GROUPSIZE 10000000
#define SLICES_PER_GROUP 7375
#define RBS_K 7375
#define RBS_DELTA 0.001
#define RBS_C 0.07
#define RBS_R 77
#define RBS_NEED 8359
/** @} */

/**
 * \ingroup 	RECEIVER
 * \brief 		Encapsulates destination socket configuration for UDP receiving.
 * \details		Stores all information required to resolve and manage a UDP endpoint
 * 				for receiving. Populated by \ref get_socket via \c getaddrinfo.
 * \note 		This structure is typically initialized via \c get_socket().
 * \warning 	The \c res field must be freed using \c freeaddrinfo() after use.
 */
typedef struct {
	struct addrinfo *dest; /**< Currently selected resolved address from the \c res list. */
	struct addrinfo *res;  /**< Full linked list returned by \c getaddrinfo(); caller must \c freeaddrinfo(). */
	int socketfd;          /**< Active UDP socket file descriptor. */
	char port[13];         /**< Listening port as a null-terminated string. */
} destination_receiver_t;

/**
 * \ingroup 	RECEIVER
 * \brief   	Arguments passed to each receiver thread at creation.
 * \details 	Each of the three listener threads receives its own instance
 *          	of this struct, configuring which socket to listen on, where
 *          	to write incoming data, and how to process each packet type.
 */
typedef struct {
	char *file_path;
	char *temp_folder;
	char *slice_path;
	destination_receiver_t *dest;
	void (*process_information)(void *, unsigned char *);
	int core;
} receive_thread_arg_t;

#endif