CC = gcc
CFLAGS = -Wall -Wextra -Wpedantic -std=c11 -O2
INCLUDES = -I ../src
LIBS = -lm

TARGET = test_rbsoliton

OBJS = rs_example.o rbsoliton.o

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(OBJS) -o $@ $(LIBS)

rs_example.o: rs_example.c
	$(CC) $(CFLAGS) $(INCLUDES) -c $<

rbsoliton.o: ../src/rbsoliton.c
	$(CC) $(CFLAGS) $(INCLUDES) -c $<

clean:
	rm -f $(TARGET) *.o

.PHONY: all clean