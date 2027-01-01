# SPDX-License-Identifier: GPL-2.0-only

zram-y	:=	zcomp.o zram_drv.o

zram-$(CONFIG_ZRAM_BACKEND_LZO)		+= backend_lzorle.o backend_lzo.o
zram-$(CONFIG_ZRAM_BACKEND_LZ4)		+= backend_lz4.o
zram-$(CONFIG_ZRAM_BACKEND_LZ4HC)	+= backend_lz4hc.o
zram-$(CONFIG_ZRAM_BACKEND_LZ4K)	+= backend_lz4k.o
zram-$(CONFIG_ZRAM_BACKEND_LZ4KD)	+= backend_lz4kd.o
zram-$(CONFIG_ZRAM_BACKEND_LZ4K_OPLUS) += backend_lz4k_oplus.o
zram-$(CONFIG_ZRAM_BACKEND_ZSTD)	+= backend_zstd.o
zram-$(CONFIG_ZRAM_BACKEND_DEFLATE)	+= backend_deflate.o
zram-$(CONFIG_ZRAM_BACKEND_842)		+= backend_842.o
zram-$(CONFIG_ZRAM_ANDROID_IOCTL)	+= zram_ioctl.o

CFLAGS_backend_lz4.o += -I$(src)/lz4/freestanding
CFLAGS_backend_lz4hc.o += -I$(src)/lz4/freestanding
ccflags-y += -I$(src)/zstd/include

zram-$(CONFIG_ZRAM_BACKEND_ZSTD) += \
	zstd/lib/zstd/common/debug.o \
	zstd/lib/zstd/common/entropy_common.o \
	zstd/lib/zstd/common/error_private.o \
	zstd/lib/zstd/common/fse_decompress.o \
	zstd/lib/zstd/common/zstd_common.o \
	zstd/lib/zstd/compress/fse_compress.o \
	zstd/lib/zstd/compress/hist.o \
	zstd/lib/zstd/compress/huf_compress.o \
	zstd/lib/zstd/compress/zstd_compress.o \
	zstd/lib/zstd/compress/zstd_compress_literals.o \
	zstd/lib/zstd/compress/zstd_compress_sequences.o \
	zstd/lib/zstd/compress/zstd_compress_superblock.o \
	zstd/lib/zstd/compress/zstd_double_fast.o \
	zstd/lib/zstd/compress/zstd_fast.o \
	zstd/lib/zstd/compress/zstd_lazy.o \
	zstd/lib/zstd/compress/zstd_ldm.o \
	zstd/lib/zstd/compress/zstd_opt.o \
	zstd/lib/zstd/compress/zstd_preSplit.o \
	zstd/lib/zstd/decompress/huf_decompress.o \
	zstd/lib/zstd/decompress/zstd_ddict.o \
	zstd/lib/zstd/decompress/zstd_decompress.o \
	zstd/lib/zstd/decompress/zstd_decompress_block.o

obj-$(CONFIG_ZRAM)	+=	zram.o
