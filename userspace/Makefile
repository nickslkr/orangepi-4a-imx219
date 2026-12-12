# make            GPU producer, camera server and offline tests
# make gles       without the Allwinner libraries
# CEDARC=DIR      CedarC prefix with include/ and lib/aarch64-linux-gnu/ (not included here)
CEDARC ?= /opt/cedarc/usr
CFLAGS ?= -O2 -Wall
GL  := $(shell pkg-config --cflags --libs egl glesv2 libdrm)
LIB := $(CEDARC)/lib/aarch64-linux-gnu
VE  := -pthread -I$(CEDARC)/include -L$(LIB) -Wl,-rpath-link,$(LIB) -lvencoder -lMemAdapter -lVE

all: gles camserver/camserver camserver/camserver_test
gles: gles/imx219_gles_producer gles/gles_debayer_test

gles/%: gles/%.c gles/shader.h
	$(CC) $(CFLAGS) -Wno-misleading-indentation -o $@ $< -lm $(GL)
camserver/camserver: camserver/camserver.c camserver/rtp.h
	$(CC) $(CFLAGS) -o $@ $< $(VE)
# same program, but TEST_YUV=frame.yuv (one I420 frame) instead of the camera
camserver/camserver_test: camserver/camserver.c camserver/rtp.h
	$(CC) $(CFLAGS) -Wno-unused-function -DTEST_FILE -o $@ $< $(VE)
h264-tune: ../tools/h264-tune/h264_tune
../tools/h264-tune/h264_tune: ../tools/h264-tune/h264_tune.c camserver/camserver.c camserver/rtp.h
	$(CC) $(CFLAGS) -Wno-unused -Wno-misleading-indentation -o $@ $< $(VE)
clean:
	rm -f gles/imx219_gles_producer gles/gles_debayer_test camserver/camserver camserver/camserver_test ../tools/h264-tune/h264_tune
.PHONY: all gles h264-tune clean
