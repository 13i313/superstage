# Path to the VCV Rack SDK (download from https://vcvrack.com/manual/Building#Building-Rack-plugins)
RACK_DIR ?= ../..

# Bigger chorus buffer than on hardware so "native rate" mode works up to 192 kHz.
FLAGS += -DSUPERSTAGE_CHORUS_DELAY_SIZE=2048

SOURCES += $(wildcard src/*.cpp)

DISTRIBUTABLES += res
DISTRIBUTABLES += $(wildcard LICENSE*)

include $(RACK_DIR)/plugin.mk
