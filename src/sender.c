/**
 * \file 		sender.c
 * \ingroup 	SENDER
 */
#include "sender.h"

/**
 * \ingroup 	SENDER
 * \brief 		Global glibc-like based pseudo-random number generator state.
 * \details		This global RNG instance is used throughout the sender implementation to
 * 				generate deterministic pseudo-random values for encoding and packet
 * 				selection. It replaces the standard library \c rand() to avoid accidental
 * 				use of weak or inconsistent randomness sources.
 * 				The generator is typically seeded once at program startup using
 * 				\c rng_seed() and then advanced using \c rng_next().
 * \note 		This RNG is not cryptographically secure and is intended only for
 * 				simulation and erasure coding randomness.
 */
RNG rng;

/**
 * \ingroup 	SENDER
 * \brief 		Initializes a UDP socket and resolves the destination address.
 * \details		This function performs DNS resolution and socket creation for a given
 * 				destination. It uses \c getaddrinfo() to resolve the IP/port pair and
 * 				iterates through the results to create a valid UDP socket.
 * 
 * 				The first successfully created socket is stored in \c dest->socketfd,
 * 				and the corresponding resolved address is stored in \c dest->dest.
 * \param 		dest  - Pointer to a \c destination_t structure containing IP and port
 *             			information. The resolved socket and address list are stored
 *             			inside this structure.
 * \note 		The address list \c dest->res must be freed later using \c freeaddrinfo().
 * \warning 	This function terminates the program on fatal errors using \c exit().
 */
void get_socket(destination_sender_t *dest) {
	int status = 1;
	struct addrinfo hints;

	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_INET; 
	hints.ai_socktype = SOCK_DGRAM; // UDP

	if ((status = getaddrinfo(dest->IP, dest->port, &hints, &(dest->res))) != 0) {		
		fprintf(stderr, "[sender] getaddrinfo failed in get_socket function: %s.\n", gai_strerror(status));	
		exit(1);
	}
	
	// loop through results and choose the first valid
	int sockfd = -1;
	for(dest->dest = dest->res; dest->dest != NULL; dest->dest = (dest->dest)->ai_next) 	{
		if ((sockfd = socket((dest->dest)->ai_family, (dest->dest)->ai_socktype, (dest->dest)->ai_protocol)) == -1) {
			perror("[sender] socket failed in get_socket function.\n");
			continue;
		}
		break;
	}
		
	// check if managed to lock
	if((dest->dest) == NULL) {
		fprintf(stderr, "[sender] Failed to initiate socket setup in get_socket function.\n");
		exit(2);		
	}
	
	#ifdef DEBUG2
		printf("[sender] Finished config for IP: %s and port: %s.\n", dest->IP, dest->port);
	#endif 

	dest->socketfd = sockfd;
}

/**
 * \ingroup 	SENDER
 * \brief 		Computes an XOR-based checksum over an entire file.
 * \details		This function calculates a simple integrity checksum by XOR-ing all
 * 				fixed-size blocks of the input file. The file is processed in chunks of
 * 				\c DATALEN bytes, and all bytes are combined using bitwise XOR to produce
 * 				a final checksum buffer.
 * 				The resulting checksum has size \c DATALEN and is initialized with the
 * 				first file block, then incrementally updated with all subsequent blocks.
 * 				This checksum is later transmitted as a special packet to allow the
 * 				receiver to verify data integrity after reconstruction.
 * \param 		fd 		  - File descriptor of the input file (must be open for reading).
 * \param 		file_size - Total size of the file in bytes.
 * \return 		Pointer to a dynamically allocated buffer of size \c DATALEN containing the computed checksum.
 * \note 		The returned buffer must be freed by the caller.
 * \warning 	This is a simple XOR checksum and is not cryptographically secure.
 */
unsigned char *get_checksum(int fd, uint32_t file_size) {
	uint32_t slices = (file_size + (DATALEN - 1))/ DATALEN; //round up
	unsigned char *checksum = (unsigned char *)malloc(DATALEN * sizeof(char));
	if(checksum == NULL) {
		perror("[sender] Checksum data failed to allocate in get_checksum function.\n");
		exit(3);
	}
	memset(checksum, 0, DATALEN * sizeof(char));
	
	unsigned char data[DATALEN];
	int n = 0;
	
	lseek(fd, 0, SEEK_SET);
	if((n = read(fd, checksum, DATALEN)) < 0) {
		perror("[sender] First read failed in get_checksum function.\n");
		exit(4);
	}
		
	for(uint32_t i=1; i<slices; i++) {
		if((n = read(fd, data, DATALEN)) < 0) {
			perror("[sender] Subsequent read failed in get_checksum function.\n");
			exit(5);
		}

		for(uint32_t j=0; j<(unsigned)n; j++) {
			*(checksum + j) = *(checksum + j) ^ data[j];
		}
	}

	#ifdef DEBUG2
		printf("Checksum computation finished.\n");
	#endif
	
	return checksum;
}

/**
 * \ingroup 	SENDER
 * \brief 		Reads a fixed-size data chunk from a file at a given index.
 * \details		This function extracts a block of size \c DATALEN from the input file
 * 				at the specified logical position. The file is accessed using \c lseek()
 * 				and read sequentially in fixed-size chunks.
 * 				If the requested block is smaller than \c DATALEN (e.g., final block),
 * 				the remaining bytes are zero-padded.
 * 				The function is used to construct raw (uncoded) packets for transmission
 * 				in the clear data stream.
 * \param 		fd 	 - File descriptor of the input file (must be open for reading).
 * \param 		part - Index of the chunk to read (0-based).
 * \return 		Pointer to a dynamically allocated buffer of size \c DATALEN
 *         		containing the requested file segment.
 * \note 		The returned buffer must be freed by the caller.
 * \warning 	This function exits the program on read or allocation failure.
 */
unsigned char *get_clear_data(int fd, uint32_t part) {
	unsigned char *data_clear = (unsigned char *)malloc(DATALEN * sizeof(char));
	if(data_clear == NULL) {
		perror("[sender] Clear data failed to allocate in get_clear_data function.\n");
		exit(6);
	}
	memset(data_clear, 0, DATALEN * sizeof(char));
	
	int n = 0;
	lseek(fd, part*DATALEN, SEEK_SET);
	if((n = read(fd, data_clear, DATALEN)) < 0) {
		perror("[sender] read failed in get_clear_data function.\n");
		exit(7);
	}

	#ifdef DEBUG2
		printf("Clear slice [%d] extraction finished.\n", part);
	#endif

	return data_clear;
}

/**
 * \ingroup 	SENDER
 * \brief 		Serializes a packet_t structure into a fixed binary buffer.
 * \details		This function converts a high-level \c packet_t structure into a
 * 				contiguous byte array suitable for UDP transmission. The output buffer
 * 				follows a strict layout defined by the protocol specification:
 * 				- File ID      	(\c FILEIDLEN bytes)
 * 				- File size    	(\c TOTALLEN bytes, big-endian encoding)
 * 				- Group number  	(\c GROUPLEN bytes, big-endian encoding)
 * 				- Part number  	(\c PARTLEN bytes, big-endian encoding)
 * 				- Data payload  	(\c DATALEN bytes)
 * 				Integer fields are serialized in network byte order (big-endian).
 * 				The file identifier is copied as a raw string and truncated if needed.
 * 				The payload is assumed to be exactly \c DATALEN bytes (zero-padded if necessary).
 * \param 		msg    - Packet structure containing metadata and payload.
 * \param 		pachet - Output buffer of size \c MAXBUFLEN that will contain the
 *               		 serialized packet.
 * \note 		The output buffer must be pre-allocated by the caller.
 * \warning 	No bounds checking is performed on \c msg.file_path length beyond FILEIDLEN.
 */
void serialize(packet_t msg, unsigned char *pachet) {
	memset(pachet, 0, MAXBUFLEN);

	// copy fileid
	uint32_t LEN = strlen (msg.file_path);
	LEN = LEN < FILEIDLEN? LEN : FILEIDLEN;
	for(uint32_t i=0; i<LEN; i++)
		*(pachet + i) = *(msg.file_path + i);
	
	// copy file size
	uint32_t offset = FILEIDLEN;
	for(uint32_t i=0; i<sizeof(uint64_t); i++){				// divide into bytes: uint64_t -> 8 bytes	
		*(pachet + offset + i) = ((msg.file_size) >> ((7-i)*8)) & 0xFF;
	}

    // copy group number
	offset = FILEIDLEN + TOTALLEN;
	for(uint32_t i=0; i<sizeof(uint32_t); i++){				// divide into bytes: uint32_t -> 4 bytes	
		*(pachet + offset + i) = ((msg.group_no) >> ((3-i)*8)) & 0xFF;
	}
	
	// copy part number
	offset = FILEIDLEN + TOTALLEN + GROUPLEN;
	for(uint32_t i=0; i<sizeof(uint32_t); i++){				// divide into bytes: uint32_t -> 4 bytes	
		*(pachet + offset + i) = ((msg.part_no) >> ((3-i)*8)) & 0xFF;
	}

	// copy data content
	offset = FILEIDLEN + TOTALLEN + GROUPLEN + PARTLEN;
	for(uint32_t i=0; i<DATALEN; i++){				
		*(pachet + offset + i) = *(msg.data + i);
	}

	#ifdef DEBUG2
		printf("Serialization finished for packet [%d].\n", msg.part_no);
	#endif
}

/**
 * \ingroup 	SENDER
 * \brief 		Sends a serialized packet over UDP to a configured destination.
 * \details		This function transmits a pre-serialized packet buffer using a UDP socket
 * 				via \c sendto(). The packet is sent to the address specified in the
 * 				\c addrinfo structure.
 * 				In normal operation, the function sends exactly \c MAXBUFLEN bytes per call.
 * 				If compiled with the \c MIMICK flag, the actual transmission is disabled
 * 				and optional debug output is printed instead.
 * \param 		sockfd - Active UDP socket file descriptor.
 * \param 		pachet - Pointer to the serialized packet buffer of size \c MAXBUFLEN.
 * \param 		dest   - Pointer to resolved destination address information.
 * \note 		This function does not retry failed transmissions.
 * \warning 	On transmission failure, the function terminates the program using \c exit().
 */
void send_slice(int sockfd, unsigned char *pachet, struct addrinfo *dest) {
	int numbytes = 0;
	
	#ifndef MIMICK
		if ((numbytes = sendto(sockfd, pachet, MAXBUFLEN, 0, dest->ai_addr, dest->ai_addrlen)) == -1) { 
			fprintf(stderr, "[sender] sendto failed for socket: %d.\n", sockfd);
			perror("");
			exit(8);
		}
	#else
		#ifdef DEBUG2
			printf("numbytes sendto = %d\n ->", numbytes);
			for(int64_t i=0; i<MAXBUFLEN; i++)
				printf("[%ld]: %x\n", i, pachet[i]);
		#endif
	#endif
}

/**
 * \ingroup 	SENDER
 * \brief 		Thread routine for transmitting raw (uncoded) file chunks over UDP.
 * \details		This thread is responsible for sending the file in its original form using
 * 				the clear transmission channel. The file is divided into fixed-size chunks
 * 				of \c DATALEN bytes and grouped into logical blocks of size \c GROUPSIZE.
 * 
 * 				For each group, the function:
 * 				- Reads sequential file chunks using \c get_clear_data()
 * 				- Serializes each chunk into a UDP packet using \c serialize()
 * 				- Sends the packet via \c send_slice()
 * 
 * 				This channel provides the baseline data stream used for reconstruction
 * 				and is not protected by any coding scheme.
 * \param 		arg - Pointer to a \c sender_thread_arg_t structure containing:
 *            		  file path, file size, loss parameter, and destination info.
 * \return 		Always returns \c NULL.
 * \note 		This routine runs concurrently with encoded transmission threads.
 * \warning 	This function performs direct file I/O and exits the program on any fatal error (e.g., open/read/write failure).
 */
void *thread_routine_sending_clear(void *arg){
	sender_thread_arg_t *args = (sender_thread_arg_t*)arg;

	// prepare file for processing
	int fd = open(args->file_path, O_RDONLY);
	if(fd == -1) {
		perror("[sender] open failed in thread_routine_sending_clear.\n");
		exit(9);
	}
    
	// prepare data struct with non-variable components
	packet_t msg;
	unsigned char *pachet = (unsigned char *)malloc(MAXBUFLEN * sizeof(char));
	if(pachet == NULL) {
		perror("[sender] Packet failed to allocate in thread_routine_sending_clear.\n");
		exit(10);
	}
	
    // add file ID and file size
	char *p = strrchr(args->file_path, '/'); 
	if(p == NULL) p = args->file_path; else p++;
	msg.file_path = p;
	msg.file_size = args->file_size;
	uint32_t no_groups = (args->file_size + (GROUPSIZE - 1))/ GROUPSIZE; 		//round up

	for(uint32_t groupID=0; groupID < no_groups; groupID++) {				
		msg.group_no = groupID;

		// send clear packets, all once
		for(uint32_t partID=0; partID < RBS_K; partID++) {
        	msg.data = get_clear_data(fd, RBS_K * groupID + partID);
			msg.part_no = partID;
			serialize(msg, pachet);
			send_slice(args->destination->socketfd, pachet, args->destination->dest);
			usleep(100);
			free(msg.data);
		}
    }

	// clean up
    if(close(fd) == -1) {
		perror("[sender] close failed in thread_routine_sending_clear.\n");
		exit(11);
	}
	free(pachet);

	return NULL;
}

/**
 * \ingroup 	SENDER
 * \brief 		Thread routine for transmitting Robust Soliton–encoded XOR packets.
 * \details		This thread implements the redundancy (FEC-like) transmission channel of the
 * 				sender using a Robust Soliton degree distribution. Instead of sending raw
 * 				file chunks, it transmits XOR-combinations of randomly selected chunks
 * 				within each group of the file.
 * 
 * 				For each 10MB group, the routine:
 * 				- Generates a Robust Soliton degree using \c rs_sample()
 * 				- Randomly selects \c degree chunk indices using a seeded RNG
 * 				- Reads the corresponding file chunks via \c get_clear_data()
 * 				- Combines them using bitwise XOR to form an encoded packet
 * 				- Serializes and sends the packet via \c serialize() and \c send_slice()
 * 
 * 				The number of encoded packets sent per group is adjusted based on the
 * 				expected channel loss to ensure successful decoding at the receiver.
 * \param 		arg - Pointer to a \c sender_thread_arg_t structure containing:
 *            		  file path, file size, loss estimate, and destination info.
 * \return 		Always returns \c NULL.
 * \note 		This thread runs concurrently with the clear transmission thread.
 * \warning 	This function allocates and frees memory per packet and exits on
 * 				fatal errors. It assumes a lossy UDP environment with no retransmission mechanism.
 */
void *thread_routine_sending_xored(void *arg){
	sender_thread_arg_t *args = (sender_thread_arg_t*)arg;

	// prepare transmission parameters
	uint32_t no_groups = (args->file_size + (GROUPSIZE - 1))/ GROUPSIZE; 		//round up

	// prepare Robust-Soliton related stuff
    RobustSoliton *rs = rs_create(
        RBS_K,              
        RBS_C,            
        RBS_DELTA            
    );
    if (!rs) { perror("[sender] RBSoliton allocation error in thread_routine_sending_xored.\n"); exit(12);}

	// prepare file for processing
	int fd = open(args->file_path, O_RDONLY);
	if(fd == -1) {
		perror("[sender] open failed in thread_routine_sending_xored.\n");
		exit(13);
	}
    
	// prepare data struct with non-variable components
	packet_t msg;
	unsigned char *pachet = (unsigned char *)malloc(MAXBUFLEN * sizeof(char));
	if(pachet == NULL) {
		perror("[sender] Packet failed to allocate in thread_routine_sending_xored.\n");
		exit(14);
	}

    // add file ID and file size
	char *p = strrchr(args->file_path, '/'); 
	if(p == NULL) p = args->file_path; else p++;
	msg.file_path = p;
	msg.file_size = args->file_size;

	// compute parameters based on expected loss
	uint32_t expected_clear_received = RBS_K * (1.0 - 1.0*(args->loss)/100);
	uint32_t min_encoded_needed = RBS_NEED - expected_clear_received;
	uint32_t encoded_to_send = ceil(min_encoded_needed / (1.0 - 1.0*(args->loss)/100));

    // handle each group separately
	uint32_t degree = 0;
	unsigned char *temp_data = NULL;

	for(uint32_t groupID=0; groupID < no_groups; groupID++) {				
		msg.group_no = groupID;

		// send xored packets according to RBSoliton distribution
		// treat a group of 10MB like it were a standalone file -> allows real-time postprocessing on receiver side
		for(uint32_t repetition=0; repetition < encoded_to_send; repetition++) {
			uint32_t r = rng_next(&rng);  // always advance
			int *indices = sample_indices(r, RBS_K, rs, &degree);

			#ifdef DEBUG
				printf("RBS xored_packet[%d]: degree=%d, indices: %d", repetition, degree, indices[0]);
				for(uint32_t partID = 1; partID < degree; partID++) printf(", %d", indices[partID]);
				printf("\n");
			#endif

			msg.data = get_clear_data(fd, groupID * RBS_K + indices[0]);
			for(uint32_t partID = 1; partID < degree; partID++)
			{
				temp_data = get_clear_data(fd, groupID * RBS_K + indices[partID]);
				for(uint32_t j=0; j<DATALEN; j++) {
					*(msg.data + j) = *(msg.data + j) ^ (*(temp_data + j));
				}
				free(temp_data);
			}
			msg.part_no = repetition;
			serialize(msg, pachet);
			send_slice(args->destination->socketfd, pachet, args->destination->dest);

			usleep(100);
			free(msg.data);
			free(indices);
		}
    }

	// clean up
    if(close(fd) == -1) {
		perror("[sender] close failed in thread_routine_sending_xored.\n");
		exit(15);
	}
	free(pachet);
	rs_free(rs);

	return NULL;
}

/**
 * \ingroup 	SENDER
 * \brief 		Thread routine for transmitting global file checksum packets.
 * \details		This thread computes and transmits a full-file XOR checksum used for
 * 				end-to-end integrity verification. The checksum is computed over all
 * 				file chunks using \c get_checksum(), producing a fixed-size digest
 * 				of \c DATALEN bytes.
 * 
 * 				The resulting checksum is serialized into a special packet where
 * 				\c part_no is set to -1 to distinguish it from regular data packets.
 * 				To increase reliability, the checksum packet is transmitted multiple
 * 				times over UDP without feedback-based retransmission.
 * \param 		arg - Pointer to a \c sender_thread_arg_t structure containing:
 *            		  file path, file size, and destination info.
 * \return 		Always returns \c NULL.
 * \note 		This thread is executed after clear and XOR transmission threads complete.
 * \warning 	The checksum is a simple XOR-based integrity mechanism and is not cryptographically secure.
 */
void *thread_routine_sending_checksum(void *arg){
	sender_thread_arg_t *args = (sender_thread_arg_t*)arg;

	// prepare file for processing
	int fd = open(args->file_path, O_RDONLY);
	if(fd == -1) {
		perror("[sender] open failed in thread_routine_sending_checksum.\n");
		exit(16);
	}
    
	// prepare data struct with non-variable components
	packet_t msg;
	unsigned char *pachet = (unsigned char *)malloc(MAXBUFLEN * sizeof(char));
	if(pachet == NULL) {
		perror("[sender] Packet failed to allocate in thread_routine_sending_checksum.\n");
		exit(17);
	}
	
    // add file ID and file size
	char *p = strrchr(args->file_path, '/'); 
	if(p == NULL) p = args->file_path; else p++;
	msg.file_path = p;
	msg.file_size = args->file_size;
	msg.group_no = (args->file_size + (GROUPSIZE - 1))/ GROUPSIZE;

	// send checksum
	msg.data = get_checksum(fd, args->file_size);
	msg.part_no = (unsigned)-1;
	serialize(msg, pachet);
	for(uint8_t i=0; i<5; i++)
		send_slice(args->destination->socketfd, pachet, args->destination->dest);
	free(msg.data);


	// clean up
    if(close(fd) == -1) {
		perror("[sender] close failed in thread_routine_sending_checksum.\n");
		exit(18);
	}
	free(pachet);

	return NULL;
}

/**
 * \ingroup 	SENDER
 * \brief 		Orchestrates full file transmission using clear, XOR, and checksum channels.
 * \details 	This function coordinates the complete sending process of a file over UDP
 * 				using a hybrid redundancy scheme composed of three parallel channels:
 * 				- Clear channel: 	transmits raw file chunks sequentially
 * 				- XOR channel: 		transmits Robust Soliton–encoded packets for redundancy
 * 				- Checksum channel: 	transmits a global XOR checksum for integrity validation
 * 
 * 				The file is first divided into fixed-size groups of \c GROUPSIZE bytes.
 * 
 * 				Two sender threads (clear and XOR) are executed in parallel using POSIX
 * 				threads, while the checksum transmission is performed afterward to ensure
 * 				receiver-side verification.
 * 
 * 				The XOR transmission adapts its redundancy level based on the estimated
 * 				channel loss parameter, increasing the number of encoded packets sent to
 * 				compensate for expected packet drops.
 * \param 		file_path 	- Path to the file to be transmitted.
 * \param 		SEED 			- Pseudo-random seed used to initialize the encoding RNG.
 * \param 		loss 			- Estimated packet loss percentage (0–50), used to adjust redundancy.
 * \param 		dest_clear 	- Destination configuration for clear channel.
 * \param 		dest_xor 		- Destination configuration for XOR-encoded channel.
 * \param 		dest_check 	- Destination configuration for checksum channel.
 * \note 		Clear and XOR transmissions are executed concurrently, while checksum
 * 				transmission is performed afterward.
 * \warning 	This function terminates the program on fatal errors (socket, thread, or file failures).
 */
void send_file(char *file_path, uint32_t SEED, uint32_t loss, destination_sender_t *dest_clear, destination_sender_t *dest_xor, destination_sender_t *dest_check) {
    // divide file into groups and handle them separately
    struct stat st;
	if(lstat(file_path, &st) == -1) {
		perror("[sender] lstat failed in send_file function.\n");
		exit(19);	
	}

	sender_thread_arg_t sender_clear;
	sender_clear.file_path = file_path;
	sender_clear.file_size = st.st_size;
	sender_clear.destination = dest_clear;
	sender_clear.loss = -1;

	rng_seed(&rng, SEED);
	sender_thread_arg_t sender_xored;
	sender_xored.file_path = file_path;
	sender_xored.file_size = st.st_size;
	sender_xored.destination = dest_xor;
	sender_xored.loss = loss;

	sender_thread_arg_t sender_checksum;
	sender_checksum.file_path = file_path;
	sender_checksum.file_size = st.st_size;
	sender_checksum.destination = dest_check;
	sender_checksum.loss = -1;
    
	// send in parallel clear and xored data
	pthread_t threadID[3];
	int ret = pthread_create(&threadID[0], NULL, thread_routine_sending_clear, (void *)(&sender_clear));
	if(ret) {
		perror("[sender] Clear packet sender thread creation failed in send_file function.\n");
		exit(20);
	}

	ret = pthread_create(&threadID[1], NULL, thread_routine_sending_xored, (void *)(&sender_xored));
	if(ret) {
		perror("[sender] Xored packet sender thread creation failed in send_file function.\n");
		exit(21);
	}

	// collect threads after they end
	if(pthread_join(threadID[0], NULL)) {
		perror("[sender] Clear packet sender thread join failed in send_file function.\n");
		exit(23);
	}
	
	if(pthread_join(threadID[1], NULL)) {
		perror("[sender] Xored packet sender thread join failed in send_file function.\n");
		exit(24);
	}

	// send checksum last so that inotify can work on receiver
	ret = pthread_create(&threadID[2], NULL, thread_routine_sending_checksum, (void *)(&sender_checksum));
	if(ret) {
		perror("[sender] Checksum packet sender thread creation failed in send_file function.\n");
		exit(22);
	}

	if(pthread_join(threadID[2], NULL)) {
		perror("[sender] Checksum packet sender thread join failed in send_file function.\n");
		exit(25);
	}
}

/**
 * \ingroup 	SENDER
 * \brief 		Entry point for the Robust Soliton UDP sender application.
 * \param[in]    argc  Must be 6.
 * \param[in]    argv
 *               - \c argv[1]: Destination IP address
 *               - \c argv[2]: Base UDP port (clear channel)
 *               - \c argv[3]: Random seed for encoding
 *               - \c argv[4]: Path to input file
 * 				 - \c argv[5]: Estimated packet loss percentage (0–50).
 * \return 		0 on success, exits with error code on failure.
 * \details		This program sends a file over UDP using a hybrid transmission scheme consisting of:
 * 				- raw (clear) packets
 * 				- Robust Soliton–encoded XOR packets
 * 				- a final checksum packet
 * 				The application opens three UDP channels (clear, XOR, checksum) on
 * 				consecutive ports and transmits the file in parallel using multithreading.
 */
int main(int argc, char *argv[]) {

	// process data from outside
	if(argc != 6) {
		fprintf(stderr, "[usage] <program> <IP> <port> <SEED> <filename> <estimated_channel_loss_%%>\n");
		fprintf(stderr, "[usage] File will be sent on 2 consecutive ports starting with <port>.\n");
		exit(26);
	}
		
	/* CONFIGURE SOCKET RELATED ELEMENTS */
	destination_sender_t *dest_clear = (destination_sender_t *)malloc(sizeof(destination_sender_t));
	destination_sender_t *dest_check = (destination_sender_t *)malloc(sizeof(destination_sender_t));
	destination_sender_t *dest_xor = (destination_sender_t *)malloc(sizeof(destination_sender_t));
	char receiver_port[13];
	
	// configure target for clear packets
	strcpy(dest_clear->port, argv[2]);
	strcpy(dest_clear->IP, argv[1]);
	get_socket(dest_clear);
	
	// configure target for xor packets
	int iport = atoi(argv[2]); 
	iport++; snprintf(receiver_port, 12, "%d", iport);
	strcpy(dest_xor->port, receiver_port);
	strcpy(dest_xor->IP, argv[1]);
	get_socket(dest_xor);

	// configure target for checksum
	iport++; snprintf(receiver_port, 12, "%d", iport);
	strcpy(dest_check->port, receiver_port);
	strcpy(dest_check->IP, argv[1]);
	get_socket(dest_check);

	/* SEND FILE */
	uint32_t loss = strtol(argv[5], NULL, 10);
	if(loss > 50)
	{
		fprintf(stderr, "[sender] Use a reasonable loss between 5 and 50.\n");
		exit(27);
	}
	uint32_t SEED = strtol(argv[3], NULL, 10);
	send_file(argv[4], SEED, loss, dest_clear, dest_xor, dest_check);

	/* CLEAN UP */
	freeaddrinfo(dest_clear->res);
	freeaddrinfo(dest_xor->res);
	freeaddrinfo(dest_check->res);
	
	if(close(dest_clear->socketfd) == -1) {
		perror("[sender] close socketfd failed for clear channel.\n");
		exit(28);
	}

	if(close(dest_xor->socketfd) == -1) {
		perror("[sender] close socketfd failed for xor channel.\n");
		exit(29);
	}
	
	if(close(dest_check->socketfd) == -1) {
		perror("[sender] close socketfd failed for checksum channel.\n");
		exit(30);
	}

	free(dest_clear);
	free(dest_xor);
	free(dest_check);
	
	return 0;
}