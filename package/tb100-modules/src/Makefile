obj-m += create_fe.o
obj-m += tb100_adapter.o
obj-m += mxl584.o
obj-m += tb100_stream_proc_drv2.o
obj-m += tb100_lpu2.o
obj-m += tb100_demux2.o
obj-m += tb100_tsm2.o
obj-m += tb100_otp2.o
obj-m += dump_mxl.o
obj-m += sram_debug.o
obj-m += tb100_spi.o

mxl584-objs := mxl5xx.o tb100_hydra.o

ccflags-y += -I$(srctree)/drivers/media/dvb-core \
             -I$(srctree)/drivers/media/dvb-frontends \
             -I$(srctree)/include/media \
             -I$(src) \
             -mno-sdata \
             -fno-asynchronous-unwind-tables \
             -fno-unwind-tables \
             -fno-dwarf2-cfi-asm \
             -Wno-missing-attributes

