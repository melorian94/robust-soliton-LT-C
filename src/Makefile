# =============================================================================
#  Makefile — sender & receiver
#  make            build both
#  make sender     build sender only
#  make receiver   build receiver only
#  make recovery   build recovery only
#  make clean      remove objects
#  make fclean     remove objects + binaries
#  make re         fclean + rebuild
# =============================================================================

CC       := gcc
CFLAGS   := -std=c11 -Wall -Wextra -O2 -g
LDFLAGS  := -lm -lpthread

TARGETS  := sender receiver recovery
.PHONY: all clean fclean re $(TARGETS)


all: $(TARGETS)

sender:  sender.o rbsoliton.o 
	$(CC) $^ -o $@ $(LDFLAGS)

receiver: 	receiver.o
	$(CC) $< -o $@ $(LDFLAGS)

recovery: 	recovery.o rbsoliton.o
	$(CC) $^ -o $@ $(LDFLAGS)



rbsoliton.o: rbsoliton.c rbsoliton.h
	$(CC) $(CFLAGS) -c $< -o $@

sender.o:   sender.c sender.h rbsoliton.h rng.h
	$(CC) $(CFLAGS) -c $< -o $@

receiver.o: receiver.c receiver.h
	$(CC) $(CFLAGS) -c $< -o $@

recovery.o: recovery.c recovery.h rbsoliton.h rng.h
	$(CC) $(CFLAGS) -c $< -o $@



clean:
	$(RM) sender.o receiver.o recovery.o rbsoliton.o sender receiver recovery

fclean: clean
	$(RM) $(TARGETS)

re: fclean all