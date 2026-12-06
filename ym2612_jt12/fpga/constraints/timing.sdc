create_clock -name clk27 -period 37.037 [get_ports {clk27}]
create_generated_clock -name clk36 -source [get_ports {clk27}] -multiply_by 4 -divide_by 3 [get_nets {clk}]
create_generated_clock -name clk_snd -source [get_ports {clk27}] -multiply_by 25 -divide_by 44 [get_nets {clk_snd}]
# The two domains only meet in the Gray-coded command FIFO, 2-FF synchronisers
# and quasi-static registers.
set_clock_groups -asynchronous -group [get_clocks {clk36}] -group [get_clocks {clk_snd}]
