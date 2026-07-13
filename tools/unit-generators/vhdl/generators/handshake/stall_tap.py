from generators.support.utils import data, ExtraSignals


def generate_stall_tap(name, params):
    # Data width of the observed channel (0 for a dataless/control channel).
    bitwidth = params["bitwidth"]
    # Width of the running stall-count accumulator threaded through the taps.
    count_width = params["count_width"]
    # Extra signals carried by the observed channel (e.g. a "spec" signal under
    # speculation). The tap ignores their values but must declare matching
    # ports so that its instantiation in the parent module is well-formed.
    extra_signals = params.get("extra_signals", None) or {}

    return _generate_stall_tap(name, bitwidth, count_width, extra_signals)


def _extra_signal_ports(extra_signals: ExtraSignals) -> list[str]:
    return [
        f"ins_{signal_name} : in std_logic_vector({signal_width} - 1 downto 0)"
        for signal_name, signal_width in extra_signals.items()
    ]


def _generate_stall_tap(name: str, bitwidth: int, count_width: int,
                        extra_signals: ExtraSignals) -> str:
    # Assemble the port list. Every observed-channel port is an input so the
    # tap only reads the channel and never drives it (in particular 'ins_ready'
    # is read, not driven, which is what makes the tap a passive observer).
    ports = [
        data(f"ins         : in  std_logic_vector({bitwidth} - 1 downto 0)",
             bitwidth),
        "ins_valid   : in  std_logic",
        "ins_ready   : in  std_logic",
        *_extra_signal_ports(extra_signals),
        f"accInStall  : in  std_logic_vector({count_width} - 1 downto 0)",
        f"accInBp     : in  std_logic_vector({count_width} - 1 downto 0)",
        f"accOutStall : out std_logic_vector({count_width} - 1 downto 0)",
        f"accOutBp    : out std_logic_vector({count_width} - 1 downto 0)",
    ]
    port_decls = ";\n    ".join(p for p in ports if p)

    return f"""
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

-- Stall tap: simulation-only, read-only observer of a single channel. On a
-- given cycle the channel is:
--   * "stalled"       when ins_ready = '1' and ins_valid = '0' (consumer ready,
--                     no producer token yet), and
--   * "backpressured" when ins_valid = '1' and ins_ready = '0' (producer token
--                     held back by the consumer).
-- The tap adds these two bits to the running counts 'accInStall'/'accInBp' and
-- forwards the results on 'accOutStall'/'accOutBp', so that a chain of taps
-- computes the total number of stalled and backpressured channels
-- combinationally. All observed-channel ports are inputs so the tap never
-- drives the circuit.
entity {name} is
  port (
    {port_decls}
  );
end entity;

architecture arch of {name} is
begin
  accOutStall <= std_logic_vector(unsigned(accInStall) + 1)
                 when (ins_ready = '1' and ins_valid = '0') else accInStall;
  accOutBp    <= std_logic_vector(unsigned(accInBp) + 1)
                 when (ins_valid = '1' and ins_ready = '0') else accInBp;
end architecture;
"""
