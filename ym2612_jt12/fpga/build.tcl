# Usage: gw_sh build.tcl   (run from the fpga/ directory)
set_device GW1NSR-LV4CQN48PC6/I5 -name GW1NSR-4C
add_file rtl/top.v
add_file rtl/clkgen.v
add_file rtl/clkgen_snd.v
add_file rtl/vgm_bus.v
add_file rtl/afifo.v
add_file rtl/snd_core.v
add_file rtl/i2s_tx32.v
add_file rtl/hram_ctrl.v
foreach f [glob rtl/jt12/*.v] { add_file $f }
foreach f [glob rtl/jt89/*.v] { add_file $f }
add_file empu/gowin_empu.vg
add_file constraints/tangnano4k.cst
add_file constraints/timing.sdc
set_option -top_module top
set_option -output_base_name tangnano4k_vgm
set_option -verilog_std sysv2017
set_option -use_mspi_as_gpio 1
set_option -use_sspi_as_gpio 1
set_option -use_done_as_gpio 0
set_option -use_reconfign_as_gpio 0
set_option -rpt_auto_place_io_info 1
set_option -timing_driven 1
# no security bit: lets the programmer read back and verify the embedded flash
set_option -bit_security 0
run all
