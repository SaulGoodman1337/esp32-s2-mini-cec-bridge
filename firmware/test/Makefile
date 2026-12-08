# Host-Simulation des CEC-Bustreibers (ohne Hardware):
# simulierte Leitung + TV-Modell, prüft TX/RX/ACK/Arbitration.
#   make -C firmware/test run
CXX ?= g++
bus_sim: bus_sim.cpp ../src/cec_bus.cpp ../src/cec_bus.h
	$(CXX) -std=gnu++17 -O1 -g -Wall -DCEC_SIM -Isim_inc -o $@ bus_sim.cpp ../src/cec_bus.cpp
run: bus_sim
	./bus_sim 0 && ./bus_sim 50 && ./bus_sim 150
clean:
	rm -f bus_sim
.PHONY: run clean
