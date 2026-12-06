create_clock -name clk27 -period 37.037 [get_ports {clk27}]
create_generated_clock -name clk36 -source [get_ports {clk27}] -multiply_by 4 -divide_by 3 [get_nets {clk}]
