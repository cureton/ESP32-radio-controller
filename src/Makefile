PROJECT = interloper
BUILD_DIR = bin

CFILES = main.c link.c usb_cdc.c usb_descriptors.c

DEVICE = STM32F411CE
OOCD_INTERFACE = stlink
OOCD_TARGET = stm32f4x

TGT_CFLAGS += -Wextra

VPATH += $(SHARED_DIR)
INCLUDES += $(patsubst %,-I%, . $(SHARED_DIR))
OPENCM3_DIR = ../libopencm3

include $(OPENCM3_DIR)/mk/genlink-config.mk
include ../rules.mk
include $(OPENCM3_DIR)/mk/genlink-rules.mk
