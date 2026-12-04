LOCAL_PATH := $(call my-dir)
include $(CLEAR_VARS)
LOCAL_MODULE    := FireJoystick
LOCAL_SRC_FILES := main.cpp
LOCAL_CFLAGS    := -O2 -mfloat-abi=softfp -DNDEBUG -std=c++17
LOCAL_C_INCLUDES := $(LOCAL_PATH)/../aml_include
LOCAL_LDLIBS    := -llog
include $(BUILD_SHARED_LIBRARY)
