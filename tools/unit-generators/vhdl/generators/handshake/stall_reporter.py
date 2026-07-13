def generate_stall_reporter(name, params):
    # Width of the incoming stall-count signal.
    count_width = params["count_width"]
    # Total number of channels tapped in the circuit (the count denominator).
    total = params["total"]

    return f"""
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

-- Stall reporter: simulation-only component that prints, on every clock cycle,
-- how many of the circuit's {total} channels are currently stalled and how many
-- are backpressured. Both counts are produced combinationally by the chain of
-- stall taps feeding 'countStall'/'countBp'.
entity {name} is
  port (
    clk        : in std_logic;
    rst        : in std_logic;
    countStall : in std_logic_vector({count_width} - 1 downto 0);
    countBp    : in std_logic_vector({count_width} - 1 downto 0)
  );
end entity;

architecture arch of {name} is
begin
  process (clk)
    variable cycle : integer := 0;
  begin
    if rising_edge(clk) then
      if rst = '1' then
        cycle := 0;
      else
        cycle := cycle + 1;
        report "STALL_INSTRUMENT: cycle=" & integer'image(cycle) &
               " stalled=" & integer'image(to_integer(unsigned(countStall))) &
               "/{total} backpressured=" &
               integer'image(to_integer(unsigned(countBp))) &
               "/{total}" severity note;
      end if;
    end if;
  end process;
end architecture;
"""
