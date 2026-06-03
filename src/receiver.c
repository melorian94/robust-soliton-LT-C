/**
 * \file 		receiver.c
 * \ingroup 	RECEIVER
 */

#include "receiver.h"

uint32_t encoded_to_receive = 0; /**< Global: number of XOR-encoded packets expected per group, computed from the loss estimate at startup. */

/**
 * \ingroup 	RECEIVER
 * \brief 		Pin the calling thread to a specific CPU core.
 * 
 * \param[in] 	core_id - Zero-based index of the target core.
 * \return    	0 on success, -1 if \p core_id is out of range,
 *              or a non-zero \c pthread_setaffinity_np error code.
 * \details     Queries the number of online processors via \c sysconf and
 *              validates \p core_id before building a \c cpu_set_t and
 *              calling \c pthread_setaffinity_np on the calling thread.
 *              Used to pin each receiver thread to a dedicated core and
 *              reduce cache contention between the clear and XOR packet handlers.
 */
int set_affinity_thread(int core_id) {
   int num_cores = sysconf(_SC_NPROCESSORS_ONLN);
   if (core_id < 0 || core_id >= num_cores)
      return -1;

   cpu_set_t cpuset;
   CPU_ZERO(&cpuset);
   CPU_SET(core_id, &cpuset);

   pthread_t current_thread = pthread_self();    
   return pthread_setaffinity_np(current_thread, sizeof(cpu_set_t), &cpuset);
}

/**
 * \ingroup 	 RECEIVER
 * \brief        Main receive loop executed by each listener thread.
 * \param[in]    arg - Pointer to a \c receive_thread_arg_t describing the
 *                     socket, storage paths, CPU affinity, and packet handler.
 * \return       Never returns normally; calls \c pthread_exit(NULL) on
 *               graceful shutdown (currently unreachable).
 * \details      Pins itself to the core specified in \c args->core via
 *               \ref set_affinity_thread, then blocks indefinitely on
 *               \c recvfrom. Each received datagram is passed verbatim to
 *               the function pointer \c args->process_information, which
 *               handles storage depending on packet type (clear, XOR, or
 *               checksum) and storage mode (single-file or multi-file).
 *               Exits the process on \c recvfrom failure.
 * \note         The thread runs an infinite loop. It is currently terminated
 *               only by process exit (e.g. \c Ctrl+C). A signal handler for
 *               graceful shutdown is listed as a TODO.
 */
void *thread_routine(void *arg) {
	receive_thread_arg_t *args = (receive_thread_arg_t *)(arg);
	struct sockaddr_storage their_addr;
	socklen_t addr_len = sizeof(their_addr);
	
	#ifdef DEBUG
		printf("[receiver] Thread starting...\n");
	#endif
	
	set_affinity_thread(args->core);
	
	unsigned char buf[MAXBUFLEN] = {0};
	int64_t numbytes;
	int sockfd = (args->dest)->socketfd;
	
	while(1) {
		if ((numbytes = recvfrom(sockfd, buf, MAXBUFLEN, 0, (struct sockaddr *)&their_addr, &addr_len)) == -1) {
			fprintf(stderr, "[receiver] recvfrom failed for socket: %d\n", sockfd);
			perror("");
			exit(1);
		}	
		args->process_information(arg, buf);
	}
	
	#ifdef DEBUG
		printf("[receiver] Thread exiting...\n");
	#endif
	pthread_exit(NULL);	
}

/**
 * \ingroup RECEIVER
 * \brief        	Create, configure, and bind a UDP socket for receiving.
 * \param[in,out] 	dest - Pointer to a \c destination_receiver_t whose \c port field
 *                         identifies the port to bind to. On success, \c dest->socketfd
 *                         and \c dest->dest are populated; \c dest->res holds the
 *                         allocated \c addrinfo chain (caller must \c freeaddrinfo).
 * \details      	Calls \c getaddrinfo with \c AF_INET / \c SOCK_DGRAM /
 *               	\c AI_PASSIVE, iterates the results, and selects the first
 *               	address for which a socket can be created, \c SO_REUSEADDR
 *               	set, and \c bind succeeds. Unlike the sender's \c get_socket,
 *               	this variant binds the socket so it can receive incoming
 *               	datagrams. Exits the process on any unrecoverable error.
 * \note         	\c SO_REUSEADDR is set to allow immediate reuse of the port
 *               	after process restart without waiting for \c TIME_WAIT to expire.
 */
void get_socket(destination_receiver_t *dest) {
	int status;
	struct addrinfo hints;
	int yes = 1;

	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_INET; 
	hints.ai_socktype = SOCK_DGRAM; // UDP
	hints.ai_flags = AI_PASSIVE; 

	if ((status = getaddrinfo(NULL, dest->port, &hints, &(dest->res))) != 0) {		
		fprintf(stderr, "[receiver] getaddrinfo failed in get_socket function: %s.\n", gai_strerror(status));	
		exit(2);
	}
	
	// loop through results and choose the first valid
	int sockfd = -1;
	for(dest->dest = dest->res; dest->dest != NULL; dest->dest = (dest->dest)->ai_next) {
		if ((sockfd = socket((dest->dest)->ai_family, (dest->dest)->ai_socktype, (dest->dest)->ai_protocol)) == -1) {
			perror("[receiver] socket failed in loop through process.\n");
			continue;
		}
		
		// clear hanging so can reuse port immediately
 		if (setsockopt(sockfd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes)) == -1) {
			perror("[receiver] setsockopt failed in get_socket function.\n");
			freeaddrinfo(dest->res);
			exit(3);
		}
		
		// bind needed for receiver, but not for sender
		if (bind(sockfd, (dest->dest)->ai_addr, (dest->dest)->ai_addrlen) == -1) {
			close(sockfd);
			perror("[receiver] bind failed in get_socket function.\n");
			continue;
		}
		
		break;
	}
		
	// check if managed to lock
	if((dest->dest) == NULL) {
		fprintf(stderr, "[receiver] Failed to initiate socket setup.\n");
		exit(4);		
	}
	
	#ifdef DEBUG
		printf("[receiver] Finished config for port: %s.\n", dest->port);
	#endif
	
	dest->socketfd = sockfd;
}

/**
 * \ingroup 	 RECEIVER
 * \brief        Receive and store a checksum packet.
 * \param[in]    arg - Pointer to \c receive_thread_arg_t with storage paths.
 * \param[in]    buf - Raw received datagram buffer of length \c MAXBUFLEN.
 * \details      Deserialises \c part_no from the packet header. If
 *               \c part_no == \c 0xFFFFFFFF (the checksum sentinel), creates
 *               the \c inotify marker file \c \<temp_folder\>/\<fileid\>.finished
 *               using \c O_EXCL to ensure it is created exactly once across
 *               duplicate checksum arrivals. If the marker already exists
 *               (\c EEXIST) the function returns silently.
 *               The raw packet buffer is then written to
 *               \c \<temp_folder\>/\<fileid\>_checksum.in for later use by the
 *               recovery process, unless that file already exists (idempotent
 *               on retransmissions). Exits on any I/O failure.
 * \note         The \c .finished file is the \c inotify trigger used by the
 *               recovery process to know the transfer is complete.
 */void process_checksum(void *arg, unsigned char *buf) {
	receive_thread_arg_t *args = (receive_thread_arg_t *)(arg);
	
	// get part number from packet
	uint32_t part_no = 0;
	unsigned char *p = buf + FILEIDLEN + TOTALLEN + GROUPLEN;
	for(uint8_t i=0; i<sizeof(uint32_t); i++){			// build from bytes: uint32_t <- 4 bytes	
		part_no = (part_no << 8) | (*(p+i));
	}

	if(part_no == (unsigned)(-1)) {
		// create local file for inotify
		char inotifypath[256];
		snprintf(inotifypath, 255, "%s/%.100s.finished", args->temp_folder, buf);
		int res = open(inotifypath, O_RDWR | O_CREAT | O_EXCL, 0666);
		if (res != -1) {
			#ifdef DEBUG
				printf("[INFO] ********* Checksum packet received: %.100s *********\n", buf);
			#endif
			close(res);
		}
		else {
			if(errno == EEXIST)
				return;
			else {
				perror("[recovery] Failed to create tempfile for checksum storage.\n");
				exit(5);
			}
		}
	}
	
	// check if file already exists -> then no longer store
	struct stat st;
	char path[256];
	snprintf(path, 255, "%s/%.100s%s", args->temp_folder, buf, args->file_path);
	if(stat(path, &st) == 0)
		return;
	
	// store information as is
	int fd = open(path, O_RDWR | O_CREAT, 0666);
	if(fd == -1) {
		perror("[receiver] open failed for checksum file in process_checksum function.\n");
		exit(6);
	}
	
	int n;
	if((n = write(fd, buf, MAXBUFLEN)) < 0) {
		perror("[receiver] write failed for checksum file in process_checksum function.\n");
		exit(9);
	}
	
	// clean up
	if(close(fd) == -1) {
		perror("[receiver] close failed for checksum file in process_checksum function.\n");
		exit(10);
	}
}

/**
 * \ingroup 	 RECEIVER
 * \brief        Receive and store a clear data packet in single-file mode.
 * \param[in]    arg - Pointer to \c receive_thread_arg_t with storage paths.
 * \param[in]    buf - Raw received datagram buffer of length \c MAXBUFLEN.
 * \details      Deserialises \c group_no and \c part_no from the packet header.
 *               Computes the flat sentinel offset as
 *               \c group_no*SLICES_PER_GROUP+part_no and checks the sentinel
 *               file \c \<fileid\>_clear_list.in. If the slot is already marked
 *               \c MAGICNUMBER the packet is a duplicate and is discarded.
 *               Otherwise the sentinel is written and the \c DATALEN-byte
 *               payload is written to \c \<fileid\>_clear_data.in at byte offset
 *               \c (group_no*SLICES_PER_GROUP+part_no)*DATALEN, placing all
 *               groups contiguously in one file. Exits on any I/O failure.
 * \note         The sentinel check-and-mark is not atomic. Concurrent duplicate
 *               arrivals on the same slot could race; in practice UDP ordering
 *               makes this unlikely but not impossible.
 */
void process_clear_data_single_file(void *arg, unsigned char *buf) {
	receive_thread_arg_t *args = (receive_thread_arg_t *)(arg);
	
	// get part number from packet
	uint32_t group_no = 0;
	unsigned char *p = buf + FILEIDLEN + TOTALLEN;
	for(uint8_t i=0; i<sizeof(uint32_t); i++){			// build from bytes: uint32_t <- 4 bytes	
		group_no = (group_no << 8) | (*(p+i));
	}

    uint32_t part_no = 0;
	p = buf + FILEIDLEN + TOTALLEN + GROUPLEN;
	for(uint8_t i=0; i<sizeof(uint32_t); i++){			// build from bytes: uint32_t <- 4 bytes	
		part_no = (part_no << 8) | (*(p+i));
	}

	// build local files' names
	char data_path[256], slice_path[256];
	snprintf(data_path, 255, "%s/%.100s%s", args->temp_folder, buf, args->file_path);
	snprintf(slice_path, 255, "%s/%.100s%s", args->temp_folder, buf, args->slice_path);

	// check if slice is already present
	int fd_slice = open(slice_path, O_RDWR | O_CREAT, 0666);
	if(fd_slice == -1) {
		perror("[receiver] open failed for slice file in process_clear_data_single_file function.\n");
		exit(11);
	}
	char aux = 0;
	uint64_t offset = group_no * SLICES_PER_GROUP + part_no;			
	lseek(fd_slice, offset, SEEK_SET);	
	if(read(fd_slice, &aux, 1) == 1 && aux == MAGICNUMBER) {
		// slice exists -> skip
		if(close(fd_slice) == -1) {
			perror("[receiver] close failed for slice file in process_clear_data_single_file function.\n");
			exit(12);
		}
		return;
	}
	else {
		// new slice -> mark in slice file
		aux = MAGICNUMBER;
		lseek(fd_slice, offset, SEEK_SET);
		if(write(fd_slice, &aux, 1) != 1) {
			perror("[receiver] write failed for slice file in process_clear_data_single_file function.\n");
			exit(13);
		}
	}
	
	// store data slice in local file
	int fd_data = open(data_path, O_RDWR | O_CREAT, 0666);
	if(fd_data == -1) {
		perror("[receiver] open failed for data file in process_clear_data_single_file function.\n");
		exit(14);
	}
	int n = 0;
	p = buf + FILEIDLEN + TOTALLEN + GROUPLEN + PARTLEN;
    uint64_t pos = (group_no * SLICES_PER_GROUP + part_no) * DATALEN;
	lseek(fd_data, pos, SEEK_SET);
	if((n = write(fd_data, p, DATALEN)) != DATALEN) {
		perror("[receiver] write less than DATALEN in process_clear_data_single_file function.\n");
		exit(15);
	}
	
	// clean up
	if(close(fd_data) == -1) {
		perror("[receiver] close failed for data file in process_clear_data_single_file function.\n");
		exit(16);
	}
	if(close(fd_slice) == -1) {
		perror("[receiver] close failed for slice file in process_clear_data_single_file function.\n");
		exit(17);
	}
}

/**
 * \ingroup 	 RECEIVER
 * \brief        Receive and store a clear data packet in multi-file mode.
 * \param[in]    arg - Pointer to \c receive_thread_arg_t with storage paths.
 * \param[in]    buf - Raw received datagram buffer of length \c MAXBUFLEN.
 * \details      Identical in logic to \ref process_clear_data_single_file but
 *               uses per-group files: the sentinel file is
 *               \c \<fileid\>_clear_list.in_\<group_no\> and the data file is
 *               \c \<fileid\>_clear_data.in_\<group_no\>. The sentinel offset is
 *               simply \c part_no and the data offset is
 *               \c part_no*DATALEN, both relative to the start of the
 *               group file. This allows the recovery process to decode and
 *               emit each group independently as soon as its file is complete,
 *               enabling real-time stream decoding. Exits on any I/O failure.
 */
void process_clear_data_multi_file(void *arg, unsigned char *buf) {
	receive_thread_arg_t *args = (receive_thread_arg_t *)(arg);
	
	// get part number from packet
	uint32_t group_no = 0;
	unsigned char *p = buf + FILEIDLEN + TOTALLEN;
	for(uint8_t i=0; i<sizeof(uint32_t); i++){			// build from bytes: uint32_t <- 4 bytes	
		group_no = (group_no << 8) | (*(p+i));
	}

    uint32_t part_no = 0;
	p = buf + FILEIDLEN + TOTALLEN + GROUPLEN;
	for(uint8_t i=0; i<sizeof(uint32_t); i++){			// build from bytes: uint32_t <- 4 bytes	
		part_no = (part_no << 8) | (*(p+i));
	}

	// build local files' names
	char data_path[256], slice_path[256];
	snprintf(data_path, 255, "%s/%.100s%s_%d", args->temp_folder, buf, args->file_path, group_no);
	snprintf(slice_path, 255, "%s/%.100s%s_%d", args->temp_folder, buf, args->slice_path, group_no);

	// check if slice is already present
	int fd_slice = open(slice_path, O_RDWR | O_CREAT, 0666);
	if(fd_slice == -1) {
		perror("[receiver] open failed for slice file in process_clear_data_multi_file function.\n");
		exit(18);
	}
	char aux = 0;
	uint64_t offset = part_no;			
	lseek(fd_slice, offset, SEEK_SET);	
	if(read(fd_slice, &aux, 1) == 1 && aux == MAGICNUMBER) {
		// slice exists -> skip
		if(close(fd_slice) == -1) {
			perror("[receiver] close failed for slice file in process_clear_data_multi_file function.\n");
			exit(19);
		}
		return;
	}
	else {
		// new slice -> mark in slice file
		aux = MAGICNUMBER;
		lseek(fd_slice, offset, SEEK_SET);
		if(write(fd_slice, &aux, 1) != 1) {
			perror("[receiver] write failed for slice file in process_clear_data_multi_file function.\n");
			exit(20);
		}
	}
	
	// store data slice in local file
	int fd_data = open(data_path, O_RDWR | O_CREAT, 0666);
	if(fd_data == -1) {
		perror("[receiver] open failed for data file in process_clear_data_multi_file function.\n");
		exit(21);
	}
	int n = 0;
	p = buf + FILEIDLEN + TOTALLEN + GROUPLEN + PARTLEN;
    uint64_t pos = part_no * DATALEN;
	lseek(fd_data, pos, SEEK_SET);
	if((n = write(fd_data, p, DATALEN)) != DATALEN) {
		perror("[receiver] write less than DATALEN in data file in process_clear_data_multi_file function.\n");
		exit(22);
	}
	
	// clean up
	if(close(fd_data) == -1) {
		perror("[receiver] close failed for data file in process_clear_data_multi_file function.\n");
		exit(23);
	}
	if(close(fd_slice) == -1) {
		perror("[receiver] close failed for slice file in process_clear_data_multi_file function.\n");
		exit(24);
	}
}

/**
 * \ingroup 	 RECEIVER
 * \brief        Receive and store an XOR-encoded packet in single-file mode.
 * \param[in]    arg - Pointer to \c receive_thread_arg_t with storage paths.
 * \param[in]    buf - Raw received datagram buffer of length \c MAXBUFLEN.
 * \details      Deserialises \c group_no and \c part_no from the header.
 *               Uses the global \c encoded_to_receive to compute the flat
 *               sentinel offset as \c group_no*encoded_to_receive+part_no
 *               within \c \<fileid\>_xor_list.in, and the data offset as
 *               \c (group_no*encoded_to_receive+part_no)*DATALEN within
 *               \c \<fileid\>_xor_data.in. Duplicate packets are discarded via
 *               the \c MAGICNUMBER sentinel. Exits on any I/O failure.
 * \note         \c encoded_to_receive is a global set once at startup from
 *               the loss estimate; it must match the value used by the sender.
 */
void process_xor_data_single_file(void *arg, unsigned char *buf) {
	receive_thread_arg_t *args = (receive_thread_arg_t *)(arg);
	
	// get part number from packet
	uint32_t group_no = 0;
	unsigned char *p = buf + FILEIDLEN + TOTALLEN;
	for(uint8_t i=0; i<sizeof(uint32_t); i++){			// build from bytes: uint32_t <- 4 bytes	
		group_no = (group_no << 8) | (*(p+i));
	}

    uint32_t part_no = 0;
	p = buf + FILEIDLEN + TOTALLEN + GROUPLEN;
	for(uint8_t i=0; i<sizeof(uint32_t); i++){			// build from bytes: uint32_t <- 4 bytes	
		part_no = (part_no << 8) | (*(p+i));
	}

	// build local files' names
	char data_path[256], slice_path[256];
	snprintf(data_path, 255, "%s/%.100s%s", args->temp_folder, buf, args->file_path);
	snprintf(slice_path, 255, "%s/%.100s%s", args->temp_folder, buf, args->slice_path);

	// check if slice is already present
	int fd_slice = open(slice_path, O_RDWR | O_CREAT, 0666);
	if(fd_slice == -1) {
		perror("[receiver] open failed for slice file in process_xor_data_single_file function.\n");
		exit(25);
	}
	char aux = 0;

	uint64_t offset = group_no * encoded_to_receive + part_no;		
		
	lseek(fd_slice, offset, SEEK_SET);	
	if(read(fd_slice, &aux, 1) == 1 && aux == MAGICNUMBER) {
		// slice exists -> skip
		if(close(fd_slice) == -1) {
			perror("[receiver] close failed for slice file in process_xor_data_single_file function.\n");
			exit(26);
		}
		return;
	}
	else {
		// new slice -> mark in slice file
		aux = MAGICNUMBER;
		lseek(fd_slice, offset, SEEK_SET);
		if(write(fd_slice, &aux, 1) != 1) {
			perror("[receiver] write failed for slice file in process_xor_data_single_file function.\n");
			exit(27);
		}
	}
	
	// store data slice in local file
	int fd_data = open(data_path, O_RDWR | O_CREAT, 0666);
	if(fd_data == -1) {
		perror("[receiver] open failed for data file in process_xor_data_single_file function.\n");
		exit(28);
	}
	int n = 0;
	p = buf + FILEIDLEN + TOTALLEN + GROUPLEN + PARTLEN;
    uint64_t pos = (group_no * encoded_to_receive + part_no) * DATALEN;

	lseek(fd_data, pos, SEEK_SET);
	if((n = write(fd_data, p, DATALEN)) != DATALEN) {
		perror("[receiver] write less than DATALEN in data file in process_xor_data_single_file function.\n");
		exit(29);
	}
	
	// clean up
	if(close(fd_data) == -1) {
		perror("[receiver] close failed for data file in process_xor_data_single_file function.\n");
		exit(30);
	}
	if(close(fd_slice) == -1) {
		perror("[receiver] close failed for slice file in process_xor_data_single_file function.\n");
		exit(31);
	}
}

/**
 * \ingroup 	 RECEIVER
 * \brief        Receive and store an XOR-encoded packet in multi-file mode.
 * \param[in]    arg - Pointer to \c receive_thread_arg_t with storage paths.
 * \param[in]    buf - Raw received datagram buffer of length \c MAXBUFLEN.
 * \details      Identical in logic to \ref process_xor_data_single_file but
 *               uses per-group files: sentinel file
 *               \c \<fileid\>_xor_list.in_\<group_no\>, data file
 *               \c \<fileid\>_xor_data.in_\<group_no\>. The sentinel offset is
 *               \c part_no and the data offset is \c part_no*DATALEN, both
 *               relative to the start of the group file. Exits on any I/O
 *               failure.
 */
void process_xor_data_multi_file(void *arg, unsigned char *buf) {
	receive_thread_arg_t *args = (receive_thread_arg_t *)(arg);
	
	// get part number from packet
	uint32_t group_no = 0;
	unsigned char *p = buf + FILEIDLEN + TOTALLEN;
	for(uint8_t i=0; i<sizeof(uint32_t); i++){			// build from bytes: uint32_t <- 4 bytes	
		group_no = (group_no << 8) | (*(p+i));
	}

    uint32_t part_no = 0;
	p = buf + FILEIDLEN + TOTALLEN + GROUPLEN;
	for(uint8_t i=0; i<sizeof(uint32_t); i++){			// build from bytes: uint32_t <- 4 bytes	
		part_no = (part_no << 8) | (*(p+i));
	}

	// build local files' names
	char data_path[256], slice_path[256];
	snprintf(data_path, 255, "%s/%.100s%s_%d", args->temp_folder, buf, args->file_path, group_no);
	snprintf(slice_path, 255, "%s/%.100s%s_%d", args->temp_folder, buf, args->slice_path, group_no);

	// check if slice is already present
	int fd_slice = open(slice_path, O_RDWR | O_CREAT, 0666);
	if(fd_slice == -1) {
		perror("[receiver] open failed for slice file in process_xor_data_multi_file function.\n");
		exit(32);
	}
	char aux = 0;

	uint64_t offset = part_no;		
		
	lseek(fd_slice, offset, SEEK_SET);	
	if(read(fd_slice, &aux, 1) == 1 && aux == MAGICNUMBER) {
		// slice exists -> skip
		if(close(fd_slice) == -1) {
			perror("[receiver] close failed for slice file in process_xor_data_multi_file function.\n");
			exit(33);
		}
		return;
	}
	else {
		// new slice -> mark in slice file
		aux = MAGICNUMBER;
		lseek(fd_slice, offset, SEEK_SET);
		if(write(fd_slice, &aux, 1) != 1) {
			perror("[receiver] write failed for slice file in process_xor_data_multi_file function.\n");
			exit(34);
		}
	}
	
	// store data slice in local file
	int fd_data = open(data_path, O_RDWR | O_CREAT, 0666);
	if(fd_data == -1) {
		perror("[receiver] open failed for data file in process_xor_data_multi_file function.\n");
		exit(35);
	}
	int n = 0;
	p = buf + FILEIDLEN + TOTALLEN + GROUPLEN + PARTLEN;
    uint64_t pos = part_no * DATALEN;

	lseek(fd_data, pos, SEEK_SET);
	if((n = write(fd_data, p, DATALEN)) != DATALEN) {
		perror("[receiver] write less than DATALEN in data file in process_xor_data_multi_file function.\n");
		exit(36);
	}
	
	// clean up
	if(close(fd_data) == -1) {
		perror("[receiver] close failed for data file in process_xor_data_multi_file function.\n");
		exit(37);
	}
	if(close(fd_slice) == -1) {
		perror("[receiver] close failed for slice file in process_xor_data_multi_file function.\n");
		exit(38);
	}
}

/**
 * \ingroup 	 RECEIVER
 * \brief        Entry point for the Robust Soliton UDP receiver application.
 * \param[in]    argc  Must be 5.
 * \param[in]    argv
 *               - \c argv[1]: base UDP port (clear on \c port, XOR on \c port+1,
 *                             checksum on \c port+2)
 *               - \c argv[2]: temp folder for storing received packet data
 *               - \c argv[3]: storage mode — \c 0 for multi-file, \c 1 for single-file
 *               - \c argv[4]: estimated channel loss percentage in [0, 50]
 * \return       0 on clean exit (currently unreachable due to infinite receive loops).
 * \details      Validates arguments, configures three UDP sockets on consecutive
 *               ports, computes \c encoded_to_receive from the loss estimate,
 *               and spawns three \c pthreads: clear packet handler pinned to
 *               core 0, XOR packet handler pinned to core 1, and checksum handler
 *               also on core 1. Thread dispatch uses function pointers set to
 *               either the single-file or multi-file handler variants based on
 *               \c argv[3]. Joins all three threads before cleaning up sockets.
 * \note         A graceful shutdown signal handler is listed as a TODO; currently
 *               the process must be killed externally after recovery is complete.
 */
int main(int argc, char *argv[]) {

	// process data from outside
	if(argc != 5) {
		fprintf(stderr, "[usage] <program> <port> <temp-folder> <multi_file-0/single_file-1> <expected_channel_loss_%%>\n");
		fprintf(stderr, "[usage] File will be received on 3 consecutive ports starting with <port>\n");
		exit(18);
	}

	// validate command line arguments
	uint32_t loss = strtol(argv[4], NULL, 10);
	if(loss > 50)
	{
		fprintf(stderr, "[receiver] Use a reasonable loss between 5 and 50.\n");
		exit(19);
	}

	uint8_t how_many_files = atoi(argv[3]);
	if(how_many_files != 0 && how_many_files !=1)
	{
		fprintf(stderr, "[receiver] Invalid parameter for selecting between single and multi-file storage.\n");
		exit(20);
	}

	// local temporary storage for file slices
	char subpaths[5][256];
	strcpy(subpaths[0], "_checksum.in");
	strcpy(subpaths[1], "_clear_data.in");
	strcpy(subpaths[2], "_clear_list.in");
	strcpy(subpaths[3], "_xor_data.in");
	strcpy(subpaths[4], "_xor_list.in");
	
	/* CONFIGURE SOCKET RELATED THINGS */
	destination_receiver_t dest_clear, dest_xor, dest_check;
	char receiver_port[13];
	
	// configure target for clear packets
	strncpy(dest_clear.port, argv[1], 12);
	get_socket(&dest_clear);
	
	// configure target for xor packets
	int iport = atoi(argv[1]); 
	iport++; snprintf(receiver_port, 12, "%d", iport);
	strcpy(dest_xor.port, receiver_port);
	get_socket(&dest_xor);

	// configure target for checksum packets
	iport++; snprintf(receiver_port, 12, "%d", iport);
	strcpy(dest_check.port, receiver_port);
	get_socket(&dest_check);

	// compute internal parameters to know where to store the data
	uint32_t expected_clear_received = RBS_K * (1.0 - 1.0*(loss)/100);
	uint32_t min_encoded_needed = RBS_NEED - expected_clear_received;
	encoded_to_receive = ceil(min_encoded_needed / (1.0 - 1.0*(loss)/100));

	/* RECEIVE FILES */
	pthread_t threadID[3];
	receive_thread_arg_t arg[3];
	int ret;
	
	// create thread to receive clear packets on the first port
	arg[0].dest = &dest_clear;
	arg[0].file_path = subpaths[1];
	arg[0].temp_folder = argv[2];
	arg[0].slice_path = subpaths[2];
	arg[0].process_information = how_many_files? process_clear_data_single_file : process_clear_data_multi_file;
	arg[0].core = 0;
	ret = pthread_create(&threadID[0], NULL, thread_routine, (void *)(&arg[0]));
	if(ret) {
		perror("[receiver] clear packet thread creation failed.\n");
		exit(21);
	}

	// create thread to receive xor packets on the third port
	arg[1].dest = &dest_xor;
	arg[1].file_path = subpaths[3];
	arg[1].temp_folder = argv[2];
	arg[1].slice_path = subpaths[4];
	arg[1].process_information = how_many_files? process_xor_data_single_file : process_xor_data_multi_file;
	arg[1].core = 1;
	ret = pthread_create(&threadID[1], NULL, thread_routine, (void *)(&arg[1]));
	if(ret) {
		perror("[receiver] clear packet thread creation failed.\n");
		exit(22);
	}

	// create thread to receive checksum packets on the second port
	arg[2].dest = &dest_check;
	arg[2].file_path = subpaths[0];
	arg[2].temp_folder = argv[2];
	arg[2].slice_path = NULL;
	arg[2].process_information = process_checksum;
	arg[2].core = 1;
	ret = pthread_create(&threadID[2], NULL, thread_routine, (void *)(&arg[2]));
	if(ret) {
		perror("[receiver] clear packet thread creation failed.\n");
		exit(23);
	}
	
	// collect threads after they end
	if(pthread_join(threadID[0], NULL)) {
		perror("[receiver] clear packet handler thread join failed.\n");
		exit(24);
	}
	
	if(pthread_join(threadID[1], NULL)) {
		perror("[receiver] xor packet handler thread join failed.\n");
		exit(25);
	}

	if(pthread_join(threadID[2], NULL)) {
		perror("[receiver] checksum packet handler thread join failed.\n");
		exit(26);
	}
	
	/* CLEAN UP */
	freeaddrinfo(dest_clear.res);
	freeaddrinfo(dest_xor.res);
	freeaddrinfo(dest_check.res);
	
	if(close(dest_clear.socketfd) == -1) {
		perror("[receiver] close for clear socket failed.\n");
		exit(27);
	}
	
	if(close(dest_xor.socketfd) == -1) {
		perror("[receiver] close for xor socket failed.\n");
		exit(28);
	}

	if(close(dest_check.socketfd) == -1) {
		perror("[receiver] close for checksum socket failed.\n");
		exit(29);
	}

	// TODO:: set signal handler for ctrl+c to exit gracefully
	
	return 0;
}






