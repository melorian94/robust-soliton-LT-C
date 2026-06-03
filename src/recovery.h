/**
 * \file 		recovery.h
 * \ingroup 	RECOVERY
 */
#ifndef __RECOVERY_RBS__
#define __RECOVERY_RBS__

#define _POSIX_C_SOURCE 200809L

#include <unistd.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/types.h>
#include <string.h>

#include "rbsoliton.h"
#include "rng.h"

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-truncation"

/**
 * \defgroup RECOVERY File Recovery
 * \brief    Peeling decoder that reconstructs the original file from
 *           received clear and XOR-encoded packets using a belief
 *           propagation (peeling) algorithm over the LT code graph.
 * \details  Implements a Luby Transform (LT) decoder for the Robust Soliton
 *           erasure coding scheme used by the sender. The file is processed
 *           in fixed-size groups; each group is decoded independently using
 *           the same LCG seed and RSD parameters as the sender, so block
 *           indices can be reproduced without transmitting them explicitly.
 *
 *           Two entry points are provided matching the receiver's storage modes:
 *           - \ref recover_single_file — decodes from monolithic data files
 *           - \ref recover_multi_file  — decodes per-group files, then concatenates
 *
 *           After decoding, the assembled file is truncated to its original
 *           size, its XOR-fold checksum is verified against the received
 *           checksum, and all temporary files are deleted.
 */

/* Essential runtime tracing — prints missing clear slice indices for each group before attempting recovery, helping diagnose which blocks need peeling. */
//#define DEBUG			
/* Verbose tracing — reserved for future fine-grained per-iteration output of the peeling loop. */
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

/* The code implements a Luby Transform (LT) / Robust Soliton decoder using a belief propagation (peeling) algorithm. 
* File Transmission Principles:
*	1. The file is divided into 10MB chunks
*	2. The 10MB chunk is then sent in clear and xored packets using RBS distribution
*	3. 10MB chunk translates to k=7375 clear packets
*	4. UDP transmission, no resend feedback -> should be very small delta = 0.001
*	5. Computing R based on this: R = c * ln(k/delta) * sqrt(k)
*			=> R = c * 1357.6
*			c below 0.05 the spike too narrow and tall, peeling is fragile for this k
*			c above 0.10 too much overhead as robustness guaranteed by delta
*			middle ground: c = 0.07
*	6. Compute number of packets to send in total: k + sqrt(k) * ln(R/delta)
*			R = 0.07 * 1357.6 = 95
*			spike at d = 7375 / 95 = approx. 77
*			needed: 8359 packets: 7375 clear and 984 xored
*	7. To account for different channel loss percentages:
*			clear received   = k * (1 - loss)
*			encoded needed   = 8,359 - clear received
*			encoded to send  = ceil(encoded_needed / (1 - loss))
*			Loss: 	0%  -> 0	
*					5% 	-> 1353	needed,  send 1425,	 overhead 19.32%
*				 	10% -> 1721 needed,	 send 1913,	 overhead 25.93%
*					15% -> 2090 needed,	 send 2459,	 overhead 33.34%
*					20% -> 2459 needed,	 send 3074,	 overhead 41.68%
*					25% -> 2828 needed,	 send 3771,	 overhead 51.13%
*					30% -> 3196 needed,  send 4566,	 overhead 61.91%
*					40% -> 3934 needed,	 send 6557,	 overhead 88.91%
*					50% -> 4671 needed,	 send 9342,	 overhead 126.67%
*/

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
 * \ingroup  RECOVERY
 * \brief    Per-XOR-packet metadata used during the peeling decode loop.
 * \details  One instance is allocated per expected XOR packet slot per group.
 *           Slots where no packet arrived are zeroed out and skipped by the
 *           peeling loop. For received slots, \c indices is populated by
 *           replaying \c sample_indices() with the corresponding LCG output,
 *           and \c encoded tracks which constituent clear blocks have been
 *           successfully peeled out.
 *
 * \note     \c indices and \c encoded are heap-allocated per slot and must
 *           be \c free()'d after decoding completes or fails.
 */
typedef struct{
    uint32_t degree;        // how many clear slices were xored together originally
    uint32_t remaining;     // how many clear slices remain in the xored slice
    int *indices;           // indices of the clear slices xored together
    uint8_t *encoded;       // 0 if still xored, MAGICNUMBER if unxored slice with current index
} indice_group_t;


#endif