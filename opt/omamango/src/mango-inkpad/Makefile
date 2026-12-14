CXX := g++
PKG_CFLAGS := $(shell pkg-config --cflags gtk+-3.0 cairo poppler-glib)
PKG_LIBS   := $(shell pkg-config --libs gtk+-3.0 cairo poppler-glib) -lcjson -lpthread

CXXFLAGS := -O2 -std=c++17 -Wall -Wextra -Wno-unused-parameter $(PKG_CFLAGS)
TARGET   := /opt/omamango/bin/mango-inkpad

all: $(TARGET)

$(TARGET): main.cpp ink_math.hpp pdf_view.hpp pad_view.hpp backend.hpp
	$(CXX) $(CXXFLAGS) -o $@ main.cpp $(PKG_LIBS)
	strip $@

clean:
	rm -f $(TARGET)
