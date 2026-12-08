CXX      := g++
CXXFLAGS := -O3 -std=c++17 -Wall -Wextra $(shell pkg-config --cflags gtk+-3.0 libcurl)
LDFLAGS  := $(shell pkg-config --libs gtk+-3.0 libcurl) -lpthread

TARGET   := theme-companion
SRC      := src/main.cpp

all: $(TARGET)

$(TARGET): $(SRC) src/ai_client.hpp src/json_mini.hpp src/agent_client.hpp src/single_instance.hpp
	$(CXX) $(CXXFLAGS) -o $(TARGET) $(SRC) $(LDFLAGS)

clean:
	rm -f $(TARGET)
