/**
 * \file    recovery.c
 * \ingroup RECOVERY
 */

 #include "recovery.h"

RNG rng; /**< Global LCG instance replayed from the sender \c SEED to reproduce block selection. */

/**
 * \ingroup  	RECOVERY
 * \brief    	Extract checksum, file size, and group count from a received checksum packet file.
 * \param[in]  	path       - Path to the \c _checksum.in file written by the receiver.
 * \param[out] 	checksum   - Allocated buffer of \c DATALEN bytes containing the XOR-fold checksum.
 *                           Caller must \c free() after use.
 * \param[out] 	fsize      - Total original file size in bytes, deserialised from the packet header.
 * \param[out] 	no_groups  - Number of groups the file was divided into, deserialised from the header.
 * \details  	Opens the checksum file, seeks to each field's offset within the
 *           	fixed packet layout, and deserialises \c file_size and \c group_no
 *           	from big-endian byte sequences. The \c DATALEN-byte checksum payload
 *           	is read directly into the allocated buffer.
 *           	Exits on any I/O or allocation failure.
 */
void extract_checksum_info(char *path, unsigned char **checksum, uint64_t *fsize, uint32_t *no_groups ){
	int checkfd = open(path, O_RDONLY);
	if(checkfd == -1) {
		fprintf(stderr,"[recovery] Error opening %s\n", path);
		perror("[recovery] ");
		exit(1);
	}

	// extract checksum
	*checksum = (unsigned char *)malloc(DATALEN * sizeof(char));
	if(*checksum == NULL) {
		perror("[recovery] extract_checksum_info failed to allocate memory for checksum.\n");
		exit(3);
	}
	
	uint32_t offset = FILEIDLEN + TOTALLEN + GROUPLEN + PARTLEN;
	lseek(checkfd, offset, SEEK_SET);
	if(read(checkfd, *checksum, DATALEN) < 1) {
		perror("[recovery] read checksum failed in extract_checksum_info function.\n");
		exit(4);
	}

	// extract file size
	unsigned char buff[TOTALLEN] = {0};

	offset = FILEIDLEN;
	lseek(checkfd, offset, SEEK_SET);
	if(read(checkfd, buff, TOTALLEN) < TOTALLEN) {
		perror("[recovery] read file size failed in extract_checksum_info function.\n");
		exit(5);
	}
	
	*fsize = 0;
	for(uint32_t i=0; i<TOTALLEN; i++){					
		*fsize = (*fsize) << 8;
		*fsize = (*fsize) | buff[i];
	}

	// extract number of groups
	unsigned char buff2[GROUPLEN] = {0};
	offset = FILEIDLEN + TOTALLEN;
	lseek(checkfd, offset, SEEK_SET);

	if(read(checkfd, buff2, GROUPLEN) < GROUPLEN) {
		perror("[recovery] read group number failed in extract_checksum_info function.\n");
		exit(5);
	}
	
	*no_groups = 0;
	for(uint32_t i=0; i<GROUPLEN; i++){					
		*no_groups = (*no_groups) << 8;
		*no_groups = (*no_groups) | buff2[i];
	}
	
	if(close(checkfd) == -1) {
		perror("[recovery] Error closing file in extract_checksum_info function.\n");
		exit(1);
	}
}

/**
 * \ingroup  	RECOVERY
 * \brief    	Delete all temporary receiver files for a completed or failed transfer.
 * \param[in] 	subpaths 	- Array of 6 path strings:
 *                      	- \c subpaths[0] — clear data file (renamed to final output on success)
 *                     	 	- \c subpaths[1] — clear sentinel bitmap root
 *                      	- \c subpaths[2] — XOR data file root
 *                      	- \c subpaths[3] — XOR sentinel bitmap root
 *                      	- \c subpaths[4] — checksum file
 *                      	- \c subpaths[5] — final output path (also used as inotify marker base)
 * \param[in] 	groups 		- Number of groups. If \c >0, selects multi-file cleanup and iterates
 *                      	over \c subpaths[1..3]_\<groupID\> files. If \c 0, selects single-file
 *                      	cleanup and deletes \c subpaths[1..3] directly.
 * \param[in] 	status  	- \c 0 on successful decode — renames \c subpaths[0] to \c subpaths[5]
 *                      	before deleting temporaries. Non-zero on failure — skips the rename.
 * \details  	Always deletes the \c .finished inotify marker file and the checksum file
 *           	regardless of \c groups or \c status. Prints a \c perror warning for each
 *           	\c unlink or \c rename failure but does not exit.
 */
void clean_tempfiles(char subpaths[][256], uint32_t groups, uint8_t status) {
	char temppath[256];

	// delete inotify file
	snprintf(temppath, 256, "%s.finished", subpaths[5]);
	if(unlink(temppath)) {
		perror("[recovery] failed to delete temporary inotify file in clean_tempfiles function.\n");
	}

	// delete checksum file
	if(unlink(subpaths[4])) {
		perror("[recovery] failed to delete temporary checksum data file in clean_tempfiles function.\n");
	}

	// rename decoded file to original name
	if(status == 0 && rename(subpaths[0], subpaths[5])) {
		perror("[recovery] failed to rename clear data file in clean_tempfiles function.\n");
	}
	
	if(groups > 0) {
		// multi-file mode
		for(uint32_t groupID = 0; groupID < groups; groupID++){
			snprintf(temppath, 256, "%s_%d", subpaths[1], groupID);
			if(unlink(temppath)) {
				perror("[recovery] failed to delete temporary clear slice file in clean_tempfiles function.\n");
			}

			snprintf(temppath, 256, "%s_%d", subpaths[2], groupID);
			if(unlink(temppath)) {
				perror("[recovery] failed to delete temporary xor-data file in clean_tempfiles function.\n");
			}

			snprintf(temppath, 256, "%s_%d", subpaths[3], groupID);
			if(unlink(temppath)) {
				perror("[recovery] failed to delete temporary xor slice file in clean_tempfiles function.\n");
			}
		}
	}
	else {
		// single-file mode
		if(unlink(subpaths[1])) {
			perror("[recovery] failed to delete temporary clear slice file in clean_tempfiles function.\n");
		}

		if(unlink(subpaths[2])) {
			perror("[recovery] failed to delete temporary xor-data file in clean_tempfiles function.\n");
		}

		if(unlink(subpaths[3])) {
			perror("[recovery] failed to delete temporary xor slice file in clean_tempfiles function.\n");
		}
	}
}

/**
 * \ingroup  	RECOVERY
 * \brief    	Print the indices of missing clear slots for a group to stdout.
 * \param[in] 	path - Path to the clear sentinel bitmap file (\c _clear_list.in or
 *                  \c _clear_list.in_\<N\>).
 * \details  	Opens the sentinel file and scans \c RBS_K bytes sequentially.
 *           	Any byte not equal to \c MAGICNUMBER corresponds to a clear block
 *           	that was not received and has not yet been recovered.
 *           	Exits on open or close failure.
 * \note     	Only active when \c DEBUG is defined. Used before beginning the
 *           	peeling loop to show which blocks require recovery.
 */
void print_missing_clear_slices(char *path) {
	int clear_slice_fd = open(path, O_RDWR);
	if(clear_slice_fd == -1) {
		perror("[recovery] Failed to open clear slice file in recover_group function.\n");
		exit(1);
	} 

	printf("Missing slices from file %s\n", path);
	unsigned char sl;
	for(uint32_t i = 0; i < RBS_K; i++) {
		if(read(clear_slice_fd, &sl, 1) != 1) break;
		if(sl != MAGICNUMBER)
			printf("%d ", i);
	}
	printf("\n");
		
	if(close(clear_slice_fd) == -1) {
		perror("[recovery] Failed to close clear slice file in recover_group function.\n");
		exit(1);
	}
}

/**
 * \ingroup  	RECOVERY
 * \brief    	Peel-decode one group from single-file mode storage.
 * \param[in]   paths           	- Array of path strings:
 *                                	- \c paths[0] — clear data file
 *                                	- \c paths[1] — clear sentinel bitmap
 *                                	- \c paths[2] — XOR data file
 *                                	- \c paths[3] — XOR sentinel bitmap
 * \param[in]   rs              	- Initialised \c RobustSoliton sampler.
 * \param[in]   groupID         	- Zero-based index of the group to decode.
 * \param[in]   encoded_received  	- Number of XOR packet slots expected for this group.
 * \return      \c 0 on full recovery, \c 1 if any block could not be recovered.
 * \details  	Allocates one \c indice_group_t per XOR slot. For each slot, advances
 *           	the global \c rng by one step regardless of whether the packet arrived,
 *          	preserving sequence alignment with the sender. For received slots,
 *           	calls \c sample_indices() to reproduce the block composition.
 *
 *           	The peeling loop iterates until no progress is made:
 *           	- Degree-1 packets write their payload directly to the clear data file
 *             	and mark the corresponding clear sentinel slot.
 *           	- Higher-degree packets XOR out any newly known clear blocks, decrement
 *             	\c remaining, and write the reduced buffer back to disk for the next round.
 *
 *           	File offsets for both clear and XOR data are computed as
 *           	\c (groupID * encoded_received + part_no) * DATALEN for XOR and
 *           	\c (indices[i] + RBS_K * groupID) * DATALEN for clear, placing
 *           	all groups contiguously in the single data files.
 *           	Exits on any I/O failure.
 * \note     	The global \c rng must be positioned at the correct sequence offset
 *           	for \c groupID before this function is called. The caller is responsible
 *           	for maintaining this invariant across groups.
 */
uint8_t recover_group_from_single_file(char paths[][256], RobustSoliton *rs, uint32_t groupID, uint32_t encoded_received) {
    indice_group_t *rbsindex = (indice_group_t*)malloc(encoded_received * sizeof(indice_group_t));
	if(rbsindex == NULL) {
		perror("[recovery] Failed to allocate memory for RBS indices in recover_group_from_single_file function.\n");
		exit(1);
	}

	#ifdef DEBUG
		print_missing_clear_slices(paths[1]);
	#endif

	// open files to prepare them for processing
	int clear_data_fd = open(paths[0], O_RDWR);
	if(clear_data_fd == -1) {
		perror("[recovery] Failed to open clear data file in recover_group_from_single_file function.\n");
		exit(1);
	} 

	int clear_slice_fd = open(paths[1], O_RDWR);
	if(clear_slice_fd == -1) {
		perror("[recovery] Failed to open clear slice file in recover_group_from_single_file function.\n");
		exit(1);
	} 

	int xor_data_fd = open(paths[2], O_RDWR);
	if(xor_data_fd == -1) {
		perror("[recovery] Failed to open xor data file in recover_group_from_single_file function.\n");
		exit(1);
	} 

	int xor_slice_fd = open(paths[3], O_RDWR);
	if(xor_slice_fd == -1) {
		perror("[recovery] Failed to open xor slice file in recover_group_from_single_file function.\n");
		exit(1);
	} 

	// handle each xored packet separately and build meta data related to indexes in RBS
	
	unsigned char sls[encoded_received];
	lseek(xor_slice_fd, groupID * encoded_received, SEEK_SET);
	if(read(xor_slice_fd, sls, sizeof(sls)) == -1) {
		perror("[recovery] Failed to read from xor slice file in recover_group_from_single_file function.\n");
		exit(1);
	}
	for(uint32_t part_no = 0; part_no < encoded_received; part_no++) {
		// advance random number generator values even if packet did not arrive
		uint32_t r = rng_next(&rng);

		// check if xored packet arrived, else skip
		if(sls[part_no] != MAGICNUMBER) {
			rbsindex[part_no].indices = NULL;
			rbsindex[part_no].encoded = NULL;
			rbsindex[part_no].degree = 0;
			rbsindex[part_no].remaining = 0;
			continue;
		}

		// find out what slice IDs are in this xored packet
		rbsindex[part_no].indices = sample_indices(r, RBS_K, rs, &(rbsindex[part_no].degree));

		// prepare markings so that we know which clear was unxored from the xored packet (0=still there, MAGICNUMBER=taken out)
		rbsindex[part_no].encoded = (uint8_t*)calloc(rbsindex[part_no].degree, sizeof(uint8_t));
		rbsindex[part_no].remaining = rbsindex[part_no].degree;
	}

	uint32_t offset = 0;
	unsigned char clear_buff[DATALEN];
	unsigned char xor_buff[DATALEN];
	int n, changed = 1;
	unsigned char sl = 0;

	// repeatedly unxor whatever can be done until no more unxors happen
	while(changed) {
		changed = 0;
		for(uint32_t part_no = 0; part_no < encoded_received; part_no++) {
			// if xor slice missing skip
			if(rbsindex[part_no].degree == 0) continue;

			// if all clears were unxored skip
			if(rbsindex[part_no].remaining == 0) continue;

			// read from xor data file the xored data slice
			offset = (groupID * encoded_received + part_no) * DATALEN;
			lseek(xor_data_fd, offset, SEEK_SET);
			if((n = read(xor_data_fd, xor_buff, sizeof(xor_buff))) == -1) {
				perror("[recovery] Failed to read from xor data file in recover_group_from_single_file function.\n");
				exit(1);
			}

			// if only one clear remains -> save to clear and erase
			if(rbsindex[part_no].remaining == 1) {
				uint32_t index = 0;
				for(index = 0; index < rbsindex[part_no].degree; index++)
					if(rbsindex[part_no].encoded[index] == 0) {
						break;
					}

				offset = (rbsindex[part_no].indices[index] + RBS_K * groupID) * DATALEN;
				lseek(clear_data_fd, offset, SEEK_SET);
				if(write(clear_data_fd, xor_buff, sizeof(xor_buff)) != sizeof(xor_buff)) {
					perror("[recovery] Failed to write to clear data file in recover_group_from_single_file function.\n");
					exit(1);
				}

				offset = (rbsindex[part_no].indices[index] + RBS_K * groupID);
				lseek(clear_slice_fd, offset, SEEK_SET);
				unsigned char sli = MAGICNUMBER;
				if(write(clear_slice_fd, &sli, sizeof(sli)) != sizeof(sli)) {
					perror("[recovery] Failed to write to clear slice file in recover_group_from_single_file function.\n");
					exit(1);
				}

				// mark as spent
				rbsindex[part_no].remaining = 0;
				rbsindex[part_no].encoded[index] = MAGICNUMBER;
				
				changed = 1;
				continue;
			}

			// more components present -> try to unxor each component if possible
			for(uint32_t slice = 0; slice < rbsindex[part_no].degree; slice++) {
				// check if current component was not already unxored
				if(rbsindex[part_no].encoded[slice] == MAGICNUMBER) continue;

				// check if current clear component arrived
				offset = (rbsindex[part_no].indices[slice] + groupID * RBS_K);
				lseek(clear_slice_fd, offset, SEEK_SET);
				// error case covered in recover_single_file; if not 1 then EOF -> missing anyway
				if(read(clear_slice_fd, &sl, 1) != 1) continue;
				if(sl != MAGICNUMBER) continue;

				// get clear data component
				offset = (rbsindex[part_no].indices[slice] + groupID * RBS_K) * DATALEN;
				lseek(clear_data_fd, offset, SEEK_SET);
				if((n = read(clear_data_fd, clear_buff, sizeof(clear_buff))) == -1) {
					perror("[recovery] Failed to read from clear data file in recover_group_from_single_file function.\n");
					exit(1);
				}

				// unxor from group
				for(uint32_t k = 0; k < DATALEN; k++) {
					xor_buff[k] = xor_buff[k] ^ clear_buff[k];
				}
				rbsindex[part_no].encoded[slice] = MAGICNUMBER;
				(rbsindex[part_no].remaining)--;
				changed = 1;
			}

			// write back xor data to the file -> maybe we can unxor next round something still
			if(rbsindex[part_no].remaining > 0) {
				offset = (part_no + groupID * encoded_received) * DATALEN;
				lseek(xor_data_fd, offset, SEEK_SET);
				if((n = write(xor_data_fd, xor_buff, sizeof(xor_buff))) != sizeof(xor_buff)) {
					perror("[recovery] Failed to write to xor data file in recover_group_from_single_file function.\n");
					exit(1);
				}
			}
		}
	}

	if(close(clear_data_fd) == -1) {
		perror("[recovery] Failed to close clear data file in recover_group_from_single_file function.\n");
		exit(1);
	}

	if(close(clear_slice_fd) == -1) {
		perror("[recovery] Failed to close clear slice file in recover_group_from_single_file function.\n");
		exit(1);
	}

	if(close(xor_data_fd) == -1) {
		perror("[recovery] Failed to close xor data file in recover_group_from_single_file function.\n");
		exit(1);
	}

	if(close(xor_slice_fd) == -1) {
		perror("[recovery] Failed to close xor slice file in recover_group_from_single_file function.\n");
		exit(1);
	}

	// check if managed to recover
	uint8_t retval = 0;
	for(uint32_t part_no = 0; part_no < encoded_received; part_no++) {
		if(rbsindex[part_no].remaining != 0) {
			fprintf(stderr, "[recovery] FAILED TO DECODE GROUP %d\n", part_no);
			fprintf(stderr, "remaining: %d, components:", rbsindex[part_no].remaining);
			for(uint32_t slice = 0; slice < rbsindex[part_no].degree; slice++){
				if(rbsindex[part_no].encoded[slice] == 0)
					fprintf(stderr, " %d", rbsindex[part_no].indices[slice]);
			}
			fprintf(stderr, "\n");
			retval = 1;
		}
	}

	// clean up
	for(uint32_t part_no = 0; part_no < encoded_received; part_no++) {
		if(rbsindex[part_no].degree != 0) {
			free(rbsindex[part_no].indices);
			free(rbsindex[part_no].encoded);
		}
	}
	free(rbsindex);

	return retval;
}

/**
 * \ingroup  	RECOVERY
 * \brief    	Reconstruct the original file from single-file mode receiver output.
 * \param[in] 	input_folder    - Directory containing the temporary \c .in files.
 * \param[in] 	input_basename  - Basename of the transmitted file.
 * \param[in] 	SEED            - LCG seed — must be identical to the sender's \c SEED.
 * \param[in] 	loss            - Integer loss percentage — must match the receiver's value.
 * \details  	Builds the six subpaths from \p input_folder and \p input_basename,
 *           	extracts file size and group count from the checksum file, seeds the
 *           	global \c rng, and initialises the \c RobustSoliton sampler.
 *
 *           	For each group, checks the clear sentinel bitmap — if all \c RBS_K
 *           	slots are marked the group is complete and \c rng_skip() fast-forwards
 *           	the LCG by \c encoded_received steps. Otherwise calls
 *           	\ref recover_group_from_single_file.
 *
 *           	After all groups are decoded, computes the XOR-fold checksum of the
 *           	assembled clear data file, truncates it to the original \p fsize,
 *           	verifies the checksum against the received value, and calls
 *           	\ref clean_tempfiles. Exits on checksum mismatch or any I/O failure.
 */
void recover_single_file(char *input_folder, char*input_basename, uint32_t SEED, uint32_t loss) {
	// build recovery data file names
    char subpaths[6][256];
    snprintf(subpaths[0], 256, "%s/%s%s", input_folder, input_basename, "_clear_data.in");
    snprintf(subpaths[1], 256, "%s/%s%s", input_folder, input_basename, "_clear_list.in");
    snprintf(subpaths[2], 256, "%s/%s%s", input_folder, input_basename, "_xor_data.in");
    snprintf(subpaths[3], 256, "%s/%s%s", input_folder, input_basename, "_xor_list.in");
    snprintf(subpaths[4], 256, "%s/%s%s", input_folder, input_basename, "_checksum.in");
    snprintf(subpaths[5], 256, "%s/%s",   input_folder, input_basename);

    // extract information from the checksum file
    unsigned char *checksum_received = NULL;
    uint64_t file_size = 0;
    uint32_t no_groups = 0; 
    extract_checksum_info(subpaths[4], &checksum_received, &file_size, &no_groups);

    // prepare Robust-Soliton and RNG
    rng_seed(&rng, SEED);
    RobustSoliton *rs = rs_create(RBS_K, RBS_C, RBS_DELTA);
    if (!rs) {
        perror("[recovery] RBSoliton allocation error in recover_single_file.\n");
        exit(12);
    }

    // compute parameters based on expected loss
    uint32_t expected_clear_received = RBS_K * (1.0 - 1.0 * loss / 100);
    uint32_t min_encoded_needed = RBS_NEED - expected_clear_received;
    uint32_t encoded_received = ceil(min_encoded_needed / (1.0 - 1.0 * loss / 100));

	// handle each group separately
	uint8_t retval = 0;
	int clear_slice_fd = 0, n;
	uint32_t k;
	unsigned char sls[RBS_K] = {0};
	if((clear_slice_fd = open(subpaths[1], O_RDWR)) == -1) {
		perror("[recovery] Failed to open clear slice file in recover_single_file function.\n");
		exit(1);
	}

	for(uint32_t groupID = 0; groupID < no_groups; groupID++) {
		// check if all clear slices arrived for the current group -> then skip recovery
		if((n = read(clear_slice_fd, sls, sizeof(sls))) == -1) {
			perror("[recovery] Failed to read from clear slice file in recover_single_file function.\n");
			exit(1);
		}

		if(n == RBS_K) {
			for(k = 0; k < RBS_K; k++) {
				if(sls[k] != MAGICNUMBER) break;
			}

			if(k == RBS_K) {
				rng_skip(&rng, encoded_received);
				continue;
			}
		}

		// missing clear slice -> begin recovery
		retval = recover_group_from_single_file(subpaths, rs, groupID, encoded_received);
		if(retval != 0) {
			// clean up
			rs_free(rs);
			free(checksum_received);
			if(close(clear_slice_fd) == -1) {
				perror("[recovery] Failed to close clear data slice file in recover_single_file function.\n");
				exit(1);
			}
			clean_tempfiles(subpaths, 0, 1);
			return;
		}
	}

	if(close(clear_slice_fd) == -1) {
		perror("[recovery] Failed to close clear data slice file in recover_single_file function.\n");
		exit(1);
	}

	// compute checksum for decoded version
	int clearfd = open(subpaths[0], O_RDWR);
	if(clearfd == -1) {
		fprintf(stderr,"[recovery] Error opening clear file at %s in recover_single_file function.\n", subpaths[0]);
		perror("[recovery] ");
		exit(1);
	}

	unsigned char *checksum_computed = (unsigned char *)malloc(DATALEN * sizeof(char));
	if(checksum_computed == NULL) {
		perror("[recovery] Checksum data failed to allocate in recover_single_file function.\n");
		exit(3);
	}
	memset(checksum_computed, 0, DATALEN * sizeof(char));

	unsigned char buffer[DATALEN];
	while((n = read(clearfd, buffer, sizeof(buffer))) > 0) {
		for(uint32_t j=0; j<(unsigned)n; j++) {
			*(checksum_computed + j) = checksum_computed[j] ^ buffer[j];
		}
	}

	// truncate back to original size and remove padding
	if(ftruncate(clearfd, file_size) == -1) {
		perror("[recovery] truncating failed in recover_single_file function.\n");
		exit(16);
	}

	// clean up
	if(close(clearfd) == -1){
		perror("[recovery] Error closing clear file in recover_single_file function.\n");
		exit(1);
	}
	rs_free(rs);

	// delete temporary files no longer of use
	clean_tempfiles(subpaths, 0, 0);

	for(uint32_t j=0; j<DATALEN; j++) {
		if(checksum_computed[j] != checksum_received[j]){
			fprintf(stderr, "[recovery] checksum verification failed.\n");
			free(checksum_received);
			free(checksum_computed);
			exit(1);
		}
	}

	fprintf(stderr, "[recovery] checksum verification SUCCESS!\n");

	free(checksum_received);
	free(checksum_computed);
}

/**
 * \ingroup  	RECOVERY
 * \brief    	Peel-decode one group from multi-file mode storage.
 * \param[in]   paths            - Array of path root strings (without group suffix):
 *                                 - \c paths[0] — clear data root
 *                                 - \c paths[1] — clear sentinel root
 *                                 - \c paths[2] — XOR data root
 *                                 - \c paths[3] — XOR sentinel root
 * \param[in]   rs               - Initialised \c RobustSoliton sampler.
 * \param[in]   groupID          - Zero-based index of the group to decode.
 * \param[in]   encoded_received - Number of XOR packet slots expected for this group.
 * \return      \c 0 on full recovery, \c 1 if any block could not be recovered.
 * \details  	Identical in algorithm to \ref recover_group_from_single_file but
 *           	opens per-group files by appending \c _\<groupID\> to each path root.
 *           	File offsets are group-local — XOR data at \c part_no*DATALEN and
 *           	clear data at \c indices[i]*DATALEN, both from the start of the
 *           	group file — allowing each group to be decoded independently as
 *           	soon as its files are complete.
 *           	Exits on any I/O failure.
 * \note     	The global \c rng must be positioned at the correct sequence offset
 *           	for \c groupID before this function is called.
 */
uint8_t recover_group_from_multi_file(char paths[][256], RobustSoliton *rs, uint32_t groupID, uint32_t encoded_received) {
	indice_group_t *rbsindex = (indice_group_t*)malloc(encoded_received * sizeof(indice_group_t));
	if(rbsindex == NULL) {
		perror("[recovery] Failed to allocate memory for RBS indices in recover_group_from_multi_file function.\n");
		exit(1);
	}

	// prepare paths for current group
	char clear_data_path[256];
	char clear_slice_path[256];
	char xor_data_path[256];
	char xor_slice_path[256];
	snprintf(clear_data_path, 	256, "%s_%d", paths[0], groupID);
	snprintf(clear_slice_path, 	256, "%s_%d", paths[1], groupID);
	snprintf(xor_data_path, 	256, "%s_%d", paths[2], groupID);
	snprintf(xor_slice_path, 	256, "%s_%d", paths[3], groupID);

	#ifdef DEBUG
		print_missing_clear_slices(clear_slice_path);
	#endif

	// open files to prepare them for processing
	int clear_data_fd = open(clear_data_path, O_RDWR);
	if(clear_data_fd == -1) {
		perror("[recovery] Failed to open clear data file in recover_group_from_multi_file function.\n");
		exit(1);
	} 

	int clear_slice_fd = open(clear_slice_path, O_RDWR);
	if(clear_slice_fd == -1) {
		perror("[recovery] Failed to open clear slice file in recover_group_from_multi_file function.\n");
		exit(1);
	} 

	int xor_data_fd = open(xor_data_path, O_RDWR);
	if(xor_data_fd == -1) {
		perror("[recovery] Failed to open xor data file in recover_group_from_multi_file function.\n");
		exit(1);
	} 

	int xor_slice_fd = open(xor_slice_path, O_RDWR);
	if(xor_slice_fd == -1) {
		perror("[recovery] Failed to open xor slice file in recover_group_from_multi_file function.\n");
		exit(1);
	} 

	// handle each xored packet separately and build meta data related to indexes in RBS
	lseek(xor_slice_fd, 0, SEEK_SET);
	unsigned char sls[encoded_received];
	if(read(xor_slice_fd, sls, encoded_received) == -1) {
		perror("[recovery] Failed to read from xor slice file in recover_group_from_multi_file function.\n");
		exit(1);
	}

	for(uint32_t part_no = 0; part_no < encoded_received; part_no++) {
		// advance random number generator values even if packet did not arrive
		uint32_t r = rng_next(&rng);

		// check if xored packet arrived, else skip
		if(sls[part_no] != MAGICNUMBER) {
			rbsindex[part_no].indices = NULL;
			rbsindex[part_no].encoded = NULL;
			rbsindex[part_no].degree = 0;
			rbsindex[part_no].remaining = 0;
			continue;
		}

		// find out what slice IDs are in this xored packet
		rbsindex[part_no].indices = sample_indices(r, RBS_K, rs, &(rbsindex[part_no].degree));

		// prepare markings so that we know which clear was unxored from the xored packet (0=still there, MAGICNUMBER=taken out)
		rbsindex[part_no].encoded = (uint8_t*)calloc(rbsindex[part_no].degree, sizeof(uint8_t));
		rbsindex[part_no].remaining = rbsindex[part_no].degree;
	}

	uint32_t offset = 0;
	unsigned char clear_buff[DATALEN];
	unsigned char xor_buff[DATALEN];
	int n, changed = 1;
	unsigned char sl = 0;

	// repeatedly unxor whatever can be done until no more unxors happen
	while(changed) {
		changed = 0;
		for(uint32_t part_no = 0; part_no < encoded_received; part_no++) {
			// if xor slice missing skip
			if(rbsindex[part_no].degree == 0) continue;

			// if all clears were unxored skip
			if(rbsindex[part_no].remaining == 0) continue;

			// read from xor data file the xored data slice
			offset = part_no * DATALEN;
			lseek(xor_data_fd, offset, SEEK_SET);
			if((n = read(xor_data_fd, xor_buff, sizeof(xor_buff))) == -1) {
				perror("[recovery] Failed to read from xor data file in recover_group_from_multi_file function.\n");
				exit(1);
			}

			// if only one clear remains -> save to clear and erase
			if(rbsindex[part_no].remaining == 1) {
				uint32_t index = 0;
				for(index = 0; index < rbsindex[part_no].degree; index++)
					if(rbsindex[part_no].encoded[index] == 0) {
						break;
					}

				offset = rbsindex[part_no].indices[index] * DATALEN;
				lseek(clear_data_fd, offset, SEEK_SET);
				if(write(clear_data_fd, xor_buff, sizeof(xor_buff)) != sizeof(xor_buff)) {
					perror("[recovery] Failed to write to clear data file in recover_group_from_multi_file function.\n");
					exit(1);
				}

				offset = rbsindex[part_no].indices[index];
				lseek(clear_slice_fd, offset, SEEK_SET);
				unsigned char sli = MAGICNUMBER;
				if(write(clear_slice_fd, &sli, sizeof(sli)) != sizeof(sli)) {
					perror("[recovery] Failed to write to clear slice file in recover_group_from_multi_file function.\n");
					exit(1);
				}

				// mark as spent
				rbsindex[part_no].remaining = 0;
				rbsindex[part_no].encoded[index] = MAGICNUMBER;
				
				changed = 1;
				continue;
			}

			// more components present -> try to unxor each component if possible
			for(uint32_t slice = 0; slice < rbsindex[part_no].degree; slice++) {
				// check if current component was not already unxored
				if(rbsindex[part_no].encoded[slice] == MAGICNUMBER) continue;

				// check if current clear component arrived
				offset = rbsindex[part_no].indices[slice];
				lseek(clear_slice_fd, offset, SEEK_SET);
				// error case covered in recover_multi_file; if not 1 then EOF -> missing anyway
				if(read(clear_slice_fd, &sl, 1) != 1) continue;
				if(sl != MAGICNUMBER) continue;

				// get clear data component
				offset = rbsindex[part_no].indices[slice] * DATALEN;
				lseek(clear_data_fd, offset, SEEK_SET);
				if((n = read(clear_data_fd, clear_buff, sizeof(clear_buff))) == -1) {
					perror("[recovery] Failed to read from clear data file in recover_group_from_multi_file function.\n");
					exit(1);
				}

				// unxor from group
				for(uint32_t k = 0; k < DATALEN; k++) {
					xor_buff[k] = xor_buff[k] ^ clear_buff[k];
				}
				rbsindex[part_no].encoded[slice] = MAGICNUMBER;
				(rbsindex[part_no].remaining)--;
				changed = 1;
			}

			// write back xor data to the file -> maybe we can unxor next round something still
			if(rbsindex[part_no].remaining > 0) {
				offset = part_no * DATALEN;
				lseek(xor_data_fd, offset, SEEK_SET);
				if((n = write(xor_data_fd, xor_buff, sizeof(xor_buff))) != sizeof(xor_buff)) {
					perror("[recovery] Failed to write to xor data file in recover_group_from_multi_file function.\n");
					exit(1);
				}
			}
		}
	}

	if(close(clear_data_fd) == -1) {
		perror("[recovery] Failed to close clear data file in recover_group_from_multi_file function.\n");
		exit(1);
	}

	if(close(clear_slice_fd) == -1) {
		perror("[recovery] Failed to close clear slice file in recover_group_from_multi_file function.\n");
		exit(1);
	}

	if(close(xor_data_fd) == -1) {
		perror("[recovery] Failed to close xor data file in recover_group_from_multi_file function.\n");
		exit(1);
	}

	if(close(xor_slice_fd) == -1) {
		perror("[recovery] Failed to close xor slice file in recover_group_from_multi_file function.\n");
		exit(1);
	}

	// check if managed to recover
	uint8_t retval = 0;
	for(uint32_t part_no = 0; part_no < encoded_received; part_no++) {
		if(rbsindex[part_no].remaining != 0) {
			fprintf(stderr, "[recovery] FAILED TO DECODE GROUP %d\n", part_no);
			fprintf(stderr, "remaining: %d, components:", rbsindex[part_no].remaining);
			for(uint32_t slice = 0; slice < rbsindex[part_no].degree; slice++){
				if(rbsindex[part_no].encoded[slice] == 0)
					fprintf(stderr, " %d", rbsindex[part_no].indices[slice]);
			}
			fprintf(stderr, "\n");
			retval = 1;
		}
	}

	// clean up
	for(uint32_t part_no = 0; part_no < encoded_received; part_no++) {
		if(rbsindex[part_no].degree != 0) {
			free(rbsindex[part_no].indices);
			free(rbsindex[part_no].encoded);
		}
	}
	free(rbsindex);

	return retval;
}

/**
 * \ingroup  	RECOVERY
 * \brief    	Reconstruct the original file from multi-file mode receiver output.
 * \param[in] 	input_folder    - Directory containing the per-group temporary \c .in files.
 * \param[in] 	input_basename  - Basename of the transmitted file.
 * \param[in] 	SEED            - LCG seed — must be identical to the sender's \c SEED.
 * \param[in] 	loss            - Integer loss percentage — must match the receiver's value.
 * \details  	Same flow as \ref recover_single_file but operates on per-group files.
 *           	After all groups are decoded, concatenates the per-group clear data files
 *           	into a single output file in group order, computing the XOR-fold checksum
 *           	in the same pass. The output file is then truncated to the original size,
 *           	the checksum is verified, and \ref clean_tempfiles removes all per-group
 *           	temporary files. Exits on checksum mismatch or any I/O failure.
 */
void recover_multi_file(char *input_folder, char *input_basename, uint32_t SEED, uint32_t loss) {
	// recovery data file name roots
	char subpaths[6][256];
	snprintf(subpaths[0], 256, "%s/%s%s", input_folder, input_basename, "_clear_data.in");
	snprintf(subpaths[1], 256, "%s/%s%s", input_folder, input_basename, "_clear_list.in");
	snprintf(subpaths[2], 256, "%s/%s%s", input_folder, input_basename, "_xor_data.in");
	snprintf(subpaths[3], 256, "%s/%s%s", input_folder, input_basename, "_xor_list.in");
	snprintf(subpaths[4], 256, "%s/%s%s", input_folder, input_basename, "_checksum.in");
	snprintf(subpaths[5], 256, "%s/%s", input_folder, input_basename);

	// extract information from the checksum
	unsigned char *checksum_received = NULL;
	uint64_t file_size = 0;
	uint32_t no_groups = 0;
	extract_checksum_info(subpaths[4], &checksum_received, &file_size, &no_groups);

	// prepare Robust-Soliton related stuff
	rng_seed(&rng, SEED);
    RobustSoliton *rs = rs_create(
        RBS_K,              
        RBS_C,            
        RBS_DELTA            
    );
    if (!rs) { perror("[sender] RBSoliton allocation error in recover_multi_file.\n"); exit(12);}

	// compute parameters based on expected loss
	uint32_t expected_clear_received = RBS_K * (1.0 - 1.0*(loss)/100);
	uint32_t min_encoded_needed = RBS_NEED - expected_clear_received;
	uint32_t encoded_received = ceil(min_encoded_needed / (1.0 - 1.0*(loss)/100));

	// handle each group separately
	uint8_t retval = 0;
	char temppath[256];
	int tempfd = 0, n;
	uint32_t k;
	unsigned char sls[RBS_K] = {0};
	for(uint32_t groupID = 0; groupID < no_groups; groupID++) {
		// check if all clear slices arrived for the current group -> then skip recovery
		snprintf(temppath, 256, "%s_%d", subpaths[1], groupID);
		if((tempfd = open(temppath, O_RDWR)) == -1) {
			perror("[recovery] Failed to open clear data slice file in recover_multi_file function.\n");
			exit(1);
		}
		if((n = read(tempfd, sls, sizeof(sls))) == -1) {
			perror("[recovery] Failed to read from clear data slice file in recover_multi_file function.\n");
			exit(1);
		}

		if(close(tempfd) == -1) {
			perror("[recovery] Failed to close clear data slice file in recover_multi_file function.\n");
			exit(1);
		}

		if(n == RBS_K) {
			for(k = 0; k < RBS_K; k++) {
				if(sls[k] != MAGICNUMBER) break;
			}

			if(k == RBS_K) {
				rng_skip(&rng, encoded_received);
				continue;
			}
		}

		// missing clear slice -> begin recovery
		retval = recover_group_from_multi_file(subpaths, rs, groupID, encoded_received);
		if(retval != 0) {
			// clean up
			rs_free(rs);
			free(checksum_received);
			clean_tempfiles(subpaths, no_groups, 1);
			return;
		}
	}

	// assemble decoded file parts into a single file and compute checksum in parallel
	int clearfd = open(subpaths[0], O_CREAT | O_RDWR, 0666);
	if(clearfd == -1) {
		fprintf(stderr,"[recovery] Error opening clear file at %s in recover_multi_file function.\n", subpaths[0]);
		perror("[recovery] ");
		exit(1);
	}

	unsigned char *checksum_computed = (unsigned char *)malloc(DATALEN * sizeof(char));
	if(checksum_computed == NULL) {
		perror("[recovery] Checksum data failed to allocate in recover_multi_file function.\n");
		exit(3);
	}
	memset(checksum_computed, 0, DATALEN * sizeof(char));

	char tempfile[256];
	unsigned char buffer[DATALEN];
	for(uint32_t groupID = 0; groupID < no_groups; groupID++) {
		snprintf(tempfile, 256, "%s_%d", subpaths[0], groupID);

		tempfd = open(tempfile, O_RDONLY);
		if(tempfd == -1) {
			fprintf(stderr,"[recovery] Error opening temporary clear file at %s\n", subpaths[0]);
			perror("[recovery] ");
			exit(1);
		}

		while((n = read(tempfd, buffer, sizeof(buffer))) > 0) {
			if(write(clearfd, buffer, n) != n) {
				perror("[recovery] Failed to write to clear file in recovery_multi_file function.\n");
				exit(1);
			}

			for(uint32_t j=0; j<(unsigned)n; j++) {
				*(checksum_computed + j) = checksum_computed[j] ^ buffer[j];
			}
		}

		if(close(tempfd) == -1){
			perror("[recovery] Error closing temporary clear file in recovery_multi_file function.\n");
			exit(1);
		}	
	}

	// truncate back to original size and remove padding
	if(ftruncate(clearfd, file_size) == -1) {
		perror("[recovery] truncating failed");
		exit(16);
	}

	// clean up
	if(close(clearfd) == -1){
		perror("[recovery] Error closing clear file in recovery_multi_file function.\n");
		exit(1);
	}
	rs_free(rs);

	// delete temporary files no longer of use
	clean_tempfiles(subpaths, no_groups, 0);

	for(uint32_t j=0; j<DATALEN; j++) {
		if(checksum_computed[j] != checksum_received[j]){
			fprintf(stderr, "[recovery] checksum verification failed.\n");
			free(checksum_received);
			free(checksum_computed);
			exit(1);
		}
	}

	fprintf(stderr, "[recovery] checksum verification SUCCESS!\n");

	free(checksum_received);
	free(checksum_computed);
}

/**
 * \ingroup  	RECOVERY
 * \brief    	Entry point for the Robust Soliton file recovery application.
 * \param[in] 	argc  Must be 6.
 * \param[in] 	argv
 *            	- \c argv[1] — input folder containing temporary receiver files
 *            	- \c argv[2] — file basename (must match what was transmitted)
 *            	- \c argv[3] — LCG seed (must match the sender's \c SEED)
 *            	- \c argv[4] — storage mode: \c 0 for multi-file, \c 1 for single-file
 *            	- \c argv[5] — estimated channel loss percentage in [0, 50]
 * \return    	0 on success; exits with a non-zero code on any failure.
 * \details   	Validates \p argc, parses \p SEED and \p loss, then dispatches to
 *            	either \ref recover_multi_file or \ref recover_single_file based on
 *            	\c argv[4]. On success the recovered file is written to
 *            	\c argv[1]/argv[2] and all temporary files are deleted.
 * \note      	Group-isolation mode (recovering a single group independently) is
 *            	listed as a TODO in the source.
 */
int main(int argc, char *argv[]) {
	
	// TO DO: add group mode to allow recovering one group in isolation

	// process data from outside
	if(argc != 6) {
		fprintf(stderr, "[usage] <program> <input-folder> <file-basename> <SEED> <multi-file=0/single-file=1> <expected_channel_loss_%%>\n");
		exit(17);
	}
	
	uint32_t SEED = strtol(argv[3], NULL, 10);
	uint32_t loss = strtol(argv[5], NULL, 10);

	if(argv[4][0] == '0') {
		// multi-file extraction
		recover_multi_file(argv[1], argv[2], SEED, loss);
	}
	else if(argv[4][0] == '1') {
		// single-file extraction
		recover_single_file(argv[1], argv[2], SEED, loss);
	}
	else {
		fprintf(stderr, "[recovery] Invalid parameter for selecting between single and multi-file storage.\n");
		exit(20);
	}
	
	return 0;
}
