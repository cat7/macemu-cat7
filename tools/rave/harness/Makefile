# Test harness for SheepShaver's host RAVE engine (no guest needed)
SRC = ../../../SheepShaver/src
CXXFLAGS = -O2 -g -Wall -Wextra -Wno-unused-parameter -DRAVE_HARNESS -I. -I$(SRC)/include

rave_harness: harness.cpp $(SRC)/rave.cpp $(SRC)/rave_soft.cpp $(SRC)/rave_backend.cpp $(SRC)/include/rave.h $(SRC)/include/rave_backend.h sysdeps.h
	$(CXX) $(CXXFLAGS) -o $@ harness.cpp $(SRC)/rave.cpp $(SRC)/rave_soft.cpp $(SRC)/rave_backend.cpp

check: rave_harness
	./rave_harness

clean:
	rm -f rave_harness

.PHONY: check clean
