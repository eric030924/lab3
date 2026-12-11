CC = gcc
CXX = g++
CFLAGS = -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Wpedantic -O2 -g
CXXFLAGS = -std=c++17 -Wall -Wextra -Wpedantic -O2 -g -fPIC
QT = Qt5Widgets Qt5Network
PROGRAMS = thread_demo bounded_buffer alternate tcp_echo_server tcp_echo_client chat_server chat_client http_server

.PHONY: all core gui test clean
all: core gui
core: $(addprefix bin/,$(PROGRAMS))
gui: bin/gui_basics bin/editor bin/messenger
bin:
	mkdir -p bin
bin/thread_demo: src/thread_demo.c | bin
	$(CC) $(CFLAGS) $< -o $@ -pthread
bin/bounded_buffer: src/bounded_buffer.c | bin
	$(CC) $(CFLAGS) $< -o $@ -pthread
bin/alternate: src/alternate.c | bin
	$(CC) $(CFLAGS) $< -o $@ -pthread
bin/tcp_echo_server: src/tcp_echo_server.c src/net.h | bin
	$(CC) $(CFLAGS) $< -o $@
bin/tcp_echo_client: src/tcp_echo_client.c src/net.h | bin
	$(CC) $(CFLAGS) $< -o $@
bin/chat_server: src/chat_server.c src/net.h | bin
	$(CC) $(CFLAGS) $< -o $@
bin/chat_client: src/chat_client.c src/net.h | bin
	$(CC) $(CFLAGS) $< -o $@
bin/http_server: src/http_server.c src/net.h | bin
	$(CC) $(CFLAGS) $< -o $@
bin/editor: src/editor.cpp | bin
	$(CXX) $(CXXFLAGS) $< -o $@ $$(pkg-config --cflags --libs $(QT))
bin/gui_basics: src/gui_basics.cpp | bin
	$(CXX) $(CXXFLAGS) $< -o $@ $$(pkg-config --cflags --libs Qt5Widgets)
bin/messenger: src/messenger.cpp src/file_transfer.cpp src/file_transfer.h | bin
	$(CXX) $(CXXFLAGS) src/messenger.cpp src/file_transfer.cpp -o $@ $$(pkg-config --cflags --libs $(QT))
bin/transfer_test: tests/transfer_test.cpp src/file_transfer.cpp src/file_transfer.h | bin
	$(CXX) $(CXXFLAGS) -Isrc tests/transfer_test.cpp src/file_transfer.cpp -o $@ $$(pkg-config --cflags --libs Qt5Core)
bin/stream_transfer_test: tests/stream_transfer_test.cpp src/file_transfer.cpp src/file_transfer.h | bin
	$(CXX) $(CXXFLAGS) -Isrc tests/stream_transfer_test.cpp src/file_transfer.cpp -o $@ $$(pkg-config --cflags --libs Qt5Core)
test: all bin/transfer_test bin/stream_transfer_test
	python3 tests/integration.py
	bin/transfer_test
	bin/stream_transfer_test
	python3 tests/stream_protocol.py
	QT_QPA_PLATFORM=offscreen bin/editor --self-test
	QT_QPA_PLATFORM=offscreen python3 tests/gui_smoke.py
	QT_QPA_PLATFORM=offscreen python3 tests/gui_transfer_cases.py
clean:
	rm -f $(addprefix bin/,$(PROGRAMS)) bin/gui_basics bin/editor bin/messenger bin/transfer_test bin/stream_transfer_test
