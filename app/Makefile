CXX      := g++
CXXFLAGS := -std=c++17 -O2 -Wall -Wextra -Iinclude $(shell mysql_config --cflags)
LDFLAGS  := $(shell mysql_config --libs) -lpthread -lrt

TARGET   := stm32-monitor
SRC      := src/main.cpp
JSON_HPP := include/json.hpp

.PHONY: all clean install uninstall

all: $(JSON_HPP) $(TARGET)

$(TARGET): $(SRC) $(JSON_HPP)
	$(CXX) $(CXXFLAGS) -o $@ $< $(LDFLAGS)
	@echo ""
	@echo "  Build sukses -> ./$(TARGET)"
	@echo ""

$(JSON_HPP):
	@echo "Mengunduh nlohmann/json..."
	@mkdir -p include
	wget -q --show-progress \
	    https://github.com/nlohmann/json/releases/download/v3.11.3/json.hpp \
	    -O include/json.hpp \
	|| curl -sL \
	    https://github.com/nlohmann/json/releases/download/v3.11.3/json.hpp \
	    -o include/json.hpp
	@echo "json.hpp siap."

install: $(TARGET)
	install -m 755 $(TARGET) /usr/local/bin/$(TARGET)
	@echo "Terpasang di /usr/local/bin/$(TARGET)"

uninstall:
	rm -f /usr/local/bin/$(TARGET)
	@echo "Dihapus dari /usr/local/bin"

clean:
	rm -f $(TARGET)
