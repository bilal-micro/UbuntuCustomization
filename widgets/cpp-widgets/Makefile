CXX      := g++
CXXFLAGS := -O3 -std=c++17 -Wall -Wextra $(shell pkg-config --cflags gtk+-3.0)
LDFLAGS  := $(shell pkg-config --libs gtk+-3.0) -lpthread

TARGET   := theme-widgets
SRC      := src/main.cpp

all: $(TARGET)

$(TARGET): $(SRC) ../cpp-assistant/src/json_mini.hpp ../cpp-assistant/src/single_instance.hpp
	$(CXX) $(CXXFLAGS) -o $(TARGET) $(SRC) $(LDFLAGS)

clean:
	rm -f $(TARGET)
