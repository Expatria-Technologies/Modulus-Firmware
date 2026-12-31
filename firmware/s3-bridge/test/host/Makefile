# Tests of the MPG arbiter on a PC: make -C firmware/s3-bridge/test/host
CXXFLAGS ?= -std=c++17 -Wall -Wextra -Werror -g -fsanitize=address,undefined

run: test_mpg_arbiter
	./test_mpg_arbiter

test_mpg_arbiter: test_mpg_arbiter.cpp ../../main/mpg_arbiter.cpp ../../main/mpg_arbiter.h
	$(CXX) $(CXXFLAGS) -I../../main -o $@ test_mpg_arbiter.cpp ../../main/mpg_arbiter.cpp

clean:
	$(RM) test_mpg_arbiter

.PHONY: run clean
