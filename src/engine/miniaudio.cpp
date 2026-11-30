// miniaudio (sound devices: voice chat, voice.cpp; the music, music.cpp), compiled once here. Those files include
// its header configured the same way (the parts the game doesn't use left out).
#define MINIAUDIO_IMPLEMENTATION
#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MA_NO_ENGINE
#include "miniaudio.h"
