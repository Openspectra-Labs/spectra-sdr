# ULPI (USB PHY) I/O timing, relative to the 60 MHz clock the PHY sends us.
# Values from the USB3320 datasheet (same family as the USB3317), clock-out mode.
# PHY -> FPGA: outputs change 1.0 to 3.5 ns after the clock.
set_input_delay  -clock ulpi0_clk -max 3.5 [get_ports {ulpi0_data[*] ulpi0_dir ulpi0_nxt}]
set_input_delay  -clock ulpi0_clk -min 1.0 [get_ports {ulpi0_data[*] ulpi0_dir ulpi0_nxt}]
# FPGA -> PHY: 5.0 ns setup, 0 ns hold.
set_output_delay -clock ulpi0_clk -max 5.0 [get_ports {ulpi0_data[*] ulpi0_stp}]
set_output_delay -clock ulpi0_clk -min 0.0 [get_ports {ulpi0_data[*] ulpi0_stp}]
