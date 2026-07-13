def generate_stall_zero(name, params):
    # Width of the stall-count accumulator seeded by this module.
    count_width = params["count_width"]

    return f"""
library ieee;
use ieee.std_logic_1164.all;

-- Seeds a stall-tap accumulator chain with a zero count.
entity {name} is
  port (
    accOut : out std_logic_vector({count_width} - 1 downto 0)
  );
end entity;

architecture arch of {name} is
begin
  accOut <= (others => '0');
end architecture;
"""
