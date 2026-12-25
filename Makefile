# make            build the engine and the VLC plugin
# make test       unit tests
comma := ,
CXX ?= g++
CC ?= gcc
# prebuilt speech library, fetched by install.sh
SPEECH ?= third_party/native-vulkan/transcribe-native-linux-x86_64-cpu-vulkan
CXXFLAGS ?= -O2 -g1
CXXFLAGS += -std=c++17 -Wall -Wextra -MMD -MP -Ithird_party/include -Ithird_party/transcribe/include
CFLAGS ?= -O2 -g1
OBJ := $(patsubst engine/%.cpp,build/engine/%.o,$(wildcard engine/*.cpp))
LIBOBJ := $(filter-out build/engine/main.o,$(OBJ))

all: build/translate-vlc build/libaisubs_plugin.so

build/engine/%.o: engine/%.cpp
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -c $< -o $@

build/translate-vlc: $(OBJ)
	$(CXX) $(LDFLAGS) $^ -o $@ -L$(SPEECH) -ltranscribe -lpthread -Wl,-rpath,'$$ORIGIN/runtime/speech' -Wl,-rpath-link,$(SPEECH)

# Only VLC's headers are needed. Its symbols are found when VLC loads the plugin.
build/libaisubs_plugin.so: plugin/aisubs.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -std=gnu11 -Wall -Wextra -Wno-unused-parameter -fPIC -shared -fvisibility=hidden \
	  -D__PLUGIN__ -D_GNU_SOURCE -D_FILE_OFFSET_BITS=64 -Ithird_party/vlc/include $< -o $@

build/unit: tests/unit.cpp $(LIBOBJ)
	$(CXX) $(CXXFLAGS) -Iengine $^ -o $@ -L$(SPEECH) -ltranscribe -lpthread -Wl,-rpath,$(abspath $(SPEECH)) -Wl,-rpath-link,$(SPEECH)

test: build/unit
	build/unit

# the engine with memory and undefined-behaviour checks, or thread checks (SAN=thread)
SAN ?= address,undefined
SPEECH_ABS := $(abspath $(SPEECH))
build/checked-$(firstword $(subst $(comma), ,$(SAN))): $(wildcard engine/*.cpp engine/*.h)
	$(CXX) $(filter-out -MMD -MP -O2,$(CXXFLAGS)) -O1 -fno-omit-frame-pointer -fsanitize=$(SAN) $(wildcard engine/*.cpp) -o $@ -L$(SPEECH) -ltranscribe -lpthread -Wl,-rpath,$(SPEECH_ABS) -Wl,-rpath-link,$(SPEECH)
checked: build/checked-$(firstword $(subst $(comma), ,$(SAN)))

clean:
	rm -rf build/engine build/translate-vlc build/libaisubs_plugin.so build/unit

-include $(OBJ:.o=.d)
.PHONY: all test checked clean
