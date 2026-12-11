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
bin/thread_demo: 02-threads/thread_demo.c | bin
	$(CC) $(CFLAGS) $< -o $@ -pthread
bin/bounded_buffer: 03-bounded-buffer/bounded_buffer.c | bin
	$(CC) $(CFLAGS) $< -o $@ -pthread
bin/alternate: 04-alternating-threads/alternate.c | bin
	$(CC) $(CFLAGS) $< -o $@ -pthread
bin/tcp_echo_server: 05-tcp-echo/tcp_echo_server.c 05-tcp-echo/net.h | bin
	$(CC) $(CFLAGS) $< -o $@
bin/tcp_echo_client: 05-tcp-echo/tcp_echo_client.c 05-tcp-echo/net.h | bin
	$(CC) $(CFLAGS) $< -o $@
bin/chat_server: 06-multi-client-chat/chat_server.c 06-multi-client-chat/net.h | bin
	$(CC) $(CFLAGS) $< -o $@
bin/chat_client: 06-multi-client-chat/chat_client.c 06-multi-client-chat/net.h | bin
	$(CC) $(CFLAGS) $< -o $@
bin/http_server: 07-http-cgi/http_server.c 07-http-cgi/net.h | bin
	$(CC) $(CFLAGS) $< -o $@
bin/editor: 09-qt-editor/editor.cpp | bin
	$(CXX) $(CXXFLAGS) $< -o $@ $$(pkg-config --cflags --libs $(QT))
bin/gui_basics: 08-gui-basics/gui_basics.cpp | bin
	$(CXX) $(CXXFLAGS) $< -o $@ $$(pkg-config --cflags --libs Qt5Widgets)
bin/messenger: 10-gui-messenger/messenger.cpp 10-gui-messenger/file_transfer.cpp 10-gui-messenger/file_transfer.h | bin
	$(CXX) $(CXXFLAGS) 10-gui-messenger/messenger.cpp 10-gui-messenger/file_transfer.cpp -o $@ $$(pkg-config --cflags --libs $(QT))
bin/transfer_test: tests/transfer_test.cpp 10-gui-messenger/file_transfer.cpp 10-gui-messenger/file_transfer.h | bin
	$(CXX) $(CXXFLAGS) -I10-gui-messenger tests/transfer_test.cpp 10-gui-messenger/file_transfer.cpp -o $@ $$(pkg-config --cflags --libs Qt5Core)
bin/stream_transfer_test: tests/stream_transfer_test.cpp 10-gui-messenger/file_transfer.cpp 10-gui-messenger/file_transfer.h | bin
	$(CXX) $(CXXFLAGS) -I10-gui-messenger tests/stream_transfer_test.cpp 10-gui-messenger/file_transfer.cpp -o $@ $$(pkg-config --cflags --libs Qt5Core)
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
