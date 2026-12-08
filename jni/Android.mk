LOCAL_PATH := $(call my-dir)
FJ_STAGE ?= 3
include $(CLEAR_VARS)
LOCAL_MODULE    := FireJoystick_s$(FJ_STAGE)
LOCAL_SRC_FILES := fire_joystick_f.cpp \
                   ../aml_include/mod/logger.cpp \
                   ../aml_include/mod/config.cpp
LOCAL_CFLAGS    := -O2 -mfloat-abi=softfp -DNDEBUG -std=c++17 -DFJ_STAGE=$(FJ_STAGE)
LOCAL_C_INCLUDES := $(LOCAL_PATH)/../aml_include
LOCAL_LDLIBS    := -llog
include $(BUILD_SHARED_LIBRARY)
