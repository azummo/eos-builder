OBJ_DIR=./build
EVB_SRCS = $(subst src/,,$(wildcard src/*.c))
EVB_OBJS = $(EVB_SRCS:%.c=$(OBJ_DIR)/%.o)

INCDIR = ./include
HDF5_CFLAGS := $(shell pkg-config --cflags hdf5 2>/dev/null)
HDF5_LIBS := $(shell pkg-config --libs hdf5 2>/dev/null)
ifeq ($(strip $(HDF5_LIBS)),)
HDF5_CFLAGS = -I/usr/include/hdf5/serial
HDF5_LIBS = -L/usr/lib/x86_64-linux-gnu/hdf5/serial -lhdf5
endif

CFLAGS = -Wall -pedantic -I$(INCDIR) $(HDF5_CFLAGS)
LFLAGS = -L/usr/local/lib

CC = gcc $(FLAGS)

LIBS = -ljemalloc -pthread -lrt -ljson-c -luuid $(HDF5_LIBS)

EXE = ./bin/evb

all: build_dirs includes $(EVB_OBJS) $(EXE)

build_dirs:
	@mkdir -p build
	@mkdir -p bin
	@mkdir -p include/evb

includes: build_dirs
	@find ./src -name "*.h" -type f -exec cp {} ./include/evb \;

$(EXE): $(EVB_OBJS)
	$(CC) -o $@ $(EVB_OBJS) $(LFLAGS) $(LIBS) $(INCLUDE)

$(OBJ_DIR)/%.o: ./src/%.c includes
	$(CC) -c -o $@ $< $(CFLAGS) $(INCLUDE)

clean: 
	-$(RM) build/*.o $(EXE) include/evb/*
