from generators.support.utils import data, ExtraSignals


def generate_ii_monitor(name, params):
    # Nesting depth of the measured loop (1 for a top-level loop) and deepest
    # depth reachable from it through its own descendants (equal to
    # loop_depth when the loop is innermost).
    loop_depth = params["loop_depth"]
    loop_max_depth = params["loop_max_depth"]
    # Extra signals carried by the observed channels (e.g. a "spec" signal under
    # speculation). The monitor ignores their values but must declare matching
    # ports so that its instantiation in the parent module is well-formed.
    entry_extra_signals = params.get("entry_extra_signals", None) or {}
    backedge_extra_signals = params.get("backedge_extra_signals", None) or {}
    exit_extra_signals = params.get("exit_extra_signals", None) or {}
    # One entry per recurrence channel of the loop; their number is what tells
    # the monitor how many of them to observe. Both are empty for a loop that
    # carries no value from one iteration to the next.
    rec_bitwidths = params.get("rec_bitwidths", None) or []
    rec_extra_signals = params.get("rec_extra_signals", None) or []

    return _generate_ii_monitor(name, loop_depth, loop_max_depth,
                                entry_extra_signals, backedge_extra_signals,
                                exit_extra_signals, rec_bitwidths,
                                rec_extra_signals)


def _extra_signal_ports(channel_name: str,
                        extra_signals: ExtraSignals) -> list[str]:
    return [
        f"{channel_name}_{signal_name} : in std_logic_vector({signal_width} - 1 downto 0)"
        for signal_name, signal_width in extra_signals.items()
    ]


def _recurrence_ports(rec_bitwidths: list[int],
                      rec_extra_signals: list[ExtraSignals]) -> list[str]:
    """Ports of the recurrence channels. Unlike the three control channels
    these carry data, so a data port is declared as well (except for a dataless
    one, for which 'data' drops it)."""
    ports = []
    for idx, bitwidth in enumerate(rec_bitwidths):
        extra_signals = rec_extra_signals[idx] if idx < len(
            rec_extra_signals) else {}
        ports += [
            data(f"rec{idx}       : in std_logic_vector({bitwidth} - 1 downto 0)",
                 bitwidth),
            f"rec{idx}_valid : in std_logic",
            f"rec{idx}_ready : in std_logic",
            *_extra_signal_ports(f"rec{idx}", extra_signals),
        ]
    return [port for port in ports if port]


def _recurrence_measurement(num_recurrences: int) -> str:
    """Body of the per-cycle measurement of the recurrence channels. Each
    channel is handled with its own 'last'/'seen' state and keeps the shortest
    interval it has been fired at; the window reports the largest of those (see
    the entity comment for why it is the shortest per channel but the largest
    across them). Each channel also counts the tokens it has passed, which is
    what the window's end is decided by."""
    if num_recurrences == 0:
        return "        -- The loop carries no value: no II to measure.\n"

    return "".join(f"""
        if rec{idx}_valid = '1' and rec{idx}_ready = '1' then
          if rec_seen({idx}) then
            if rec_ii({idx}) = 0 or cycle - rec_last({idx}) < rec_ii({idx}) then
              rec_ii({idx}) := cycle - rec_last({idx});
            end if;
          end if;
          rec_last({idx}) := cycle;
          rec_seen({idx}) := true;
          rec_count({idx}) := rec_count({idx}) + 1;
        end if;
""" for idx in range(num_recurrences))


def _drained_body(num_recurrences: int) -> str:
    """Body of the function deciding whether every recurrence channel has
    passed all of the activation's tokens. A loop carrying nothing has nothing to wait
    for; note that its arrays still hold a dummy element, so the loop below
    cannot be used for it."""
    if num_recurrences == 0:
        return "      return true;"

    return """      for idx in rec_count'range loop
        if rec_count(idx) < tokens then
          return false;
        end if;
      end loop;
      return true;"""


def _generate_ii_monitor(name: str, loop_depth: int, loop_max_depth: int,
                         entry_extra_signals: ExtraSignals,
                         backedge_extra_signals: ExtraSignals,
                         exit_extra_signals: ExtraSignals,
                         rec_bitwidths: list[int],
                         rec_extra_signals: list[ExtraSignals]) -> str:
    # Assemble the port list. All ports are inputs so the monitor never drives
    # the circuit (it only taps existing wires). The three control channels are
    # dataless, so only their valid/ready wires are declared.
    ports = [
        "clk            : in std_logic",
        "rst            : in std_logic",
        # Entry channel: a control merge input fed from outside the loop.
        "entry_valid    : in std_logic",
        "entry_ready    : in std_logic",
        *_extra_signal_ports("entry", entry_extra_signals),
        # Back-edge channel: a control merge input fed from inside the loop.
        "backedge_valid : in std_logic",
        "backedge_ready : in std_logic",
        *_extra_signal_ports("backedge", backedge_extra_signals),
        # Exit channel: a loop-exit branch result leaving the loop.
        "exit_valid     : in std_logic",
        "exit_ready     : in std_logic",
        *_extra_signal_ports("exit", exit_extra_signals),
        # Recurrence channels: the outputs of the loop-carried muxes.
        *_recurrence_ports(rec_bitwidths, rec_extra_signals),
    ]
    port_decls = ";\n    ".join(ports)

    num_recurrences = len(rec_bitwidths)
    drained_body = _drained_body(num_recurrences)
    # 'rec_last' and 'rec_seen' are indexed by channel, and VHDL has no null
    # range, so the arrays are declared with one dummy element when the loop
    # carries nothing (the measurement below is then empty and never reads it).
    rec_range = f"0 to {max(num_recurrences, 1) - 1}"

    return f"""
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

-- II monitor: simulation-only component that measures the initiation interval
-- (II) of a loop at nesting depth {loop_depth} (of {loop_max_depth} in its
-- nest) by observing the loop header control merge's input channels, the
-- loop-exit channel and the loop's recurrence channels.
--
-- All ports are inputs so that the monitor passively reads existing signals
-- without driving any of them, avoiding multiple-driver conflicts with the
-- actual circuit. Any extra signals on the observed channels are declared (so
-- the instantiation matches) but left unused, as is the data of a recurrence
-- channel: only its handshake is of interest.
--
-- Measurement logic. The control side only counts iterations:
--   * entry channel fires (entry_valid and entry_ready): an activation from
--     outside the loop begins.
--   * back-edge channel fires (backedge_valid and backedge_ready): it advances
--     by one iteration.
--   * exit channel fires (exit_valid and exit_ready): the loop's control has
--     left, which fixes how many iterations the activation ran. The activation
--     is queued, not reported.
-- while the data side measures and ends the windows:
--   * a recurrence channel fires: the interval since that same channel last
--     fired is one initiation interval of the loop. The reported "II" is the
--     shortest interval each channel was fired at, maximized over the channels.
--   * every recurrence channel has passed as many tokens as the queue's oldest
--     activation ran iterations: that activation has drained, so all of its
--     intervals have been seen; it is reported and retired, and those tokens
--     are charged to it.
--
-- A window is therefore delimited by the data at both ends, which it has to be
-- because the control is not where the loop's timing lives. Ending it at the
-- exit would truncate it, and by a lot: the control leaves long before the last
-- iteration's value has come round, so an unknown number of the final intervals
-- -- on a 12-cycle recurrence run for 7 iterations, two of the six -- would
-- never be observed, and a loop whose shortest interval is among them reported
-- too slow.
--
-- Beginning it at the entry is just as wrong, which is why activations are
-- queued rather than measured one at a time: an inner loop is commonly
-- re-entered while the previous activation's values are still coming round, and
-- restarting the measurement there would cut that activation short in exactly
-- the same way. Queueing lets the control run as far ahead as it likes; the
-- tokens are charged to activations strictly in order, so each window sees
-- precisely the intervals of its own.
--
-- Both rest on each observed mux passing exactly one token per iteration, which
-- holds by construction: they are the loop header's, so an iteration cannot
-- proceed without them. The queue is bounded; should the control ever run
-- further ahead than it holds, the oldest activation is reported as it stands.
-- Such a window, and only such a window, carries "drained=false", and its II
-- can only be too large: what it is missing are intervals it never saw, any of
-- which may have been shorter than the ones it did. An activation still queued
-- when the simulation ends is simply never reported.
--
-- The II is measured on the recurrence channels rather than on the control
-- network because only they are paced by the loop-carried dependency: a
-- recurrence channel carries an iteration the value the previous iteration
-- computed, so it cannot fire again before that computation has come all the
-- way round. The control network forms a much shorter cycle of its own and is
-- only coupled to the data through the buffers feeding the muxes, so it runs
-- ahead of the recurrence until those fill up -- which, on a loop of a few
-- iterations, is the whole activation. The average interval between control
-- tokens ("IIctrl" below) is reported alongside as it is what earlier versions
-- of this monitor measured, but it reads too low on short activations.
--
-- The shortest interval is taken per channel because a longer one does not
-- witness the loop-carried dependency: the interval an activation opens with is
-- typically one cycle longer than the rest (the initial value reaches the mux
-- along a different path than the ones the loop feeds back), and an iteration
-- delayed by something other than the recurrence -- memory contention, a
-- shared unit, an enclosing loop -- stretches its interval too. What no
-- interval can do is fall below the dependency, so the shortest of them is the
-- II the loop actually sustains.
--
-- The largest is then taken across the channels because a loop usually carries
-- several values of which only the slowest sets its II: one carrying, say, a
-- loop-invariant value sits on a short cycle of its own and, exactly like the
-- control network, runs ahead of the recurrence that matters.
--
-- A window's iteration count is always reported (including for loops that ran
-- 0 or 1 times); an II is only reported once it has actually been observed
-- (a loop that carries no value, or one that did not run enough iterations to
-- fire any channel twice, reports "n/a" instead).
entity {name} is
  port (
    {port_decls}
  );
end entity;

architecture arch of {name} is
  type int_array is array (natural range <>) of integer;
  type bool_array is array (natural range <>) of boolean;

  -- How many activations may have left the loop with their data still coming
  -- round, i.e. how far the control is allowed to run ahead of it.
  constant QUEUE_DEPTH : integer := 16;
begin
  process (clk)
    variable cycle       : integer := 0;
    -- The activation currently between its entry and its exit, which is the one
    -- the control is counting iterations for.
    variable measuring   : boolean := false;
    variable start_cyc   : integer := 0;
    variable last_cyc    : integer := 0;
    variable iters       : integer := 0;
    -- Activations that have left the loop and whose data has yet to drain,
    -- oldest first. Their tokens are charged to them in this order.
    variable q_iters     : int_array(0 to QUEUE_DEPTH - 1) := (others => 0);
    variable q_start     : int_array(0 to QUEUE_DEPTH - 1) := (others => 0);
    variable q_last      : int_array(0 to QUEUE_DEPTH - 1) := (others => 0);
    variable q_head      : integer := 0;
    variable q_size      : integer := 0;
    -- Cycle at which each recurrence channel last fired, whether it has fired
    -- at all yet, the shortest interval it has been fired at so far (zero until
    -- it has fired twice) and how many tokens it has passed towards the oldest
    -- queued activation.
    variable rec_last    : int_array({rec_range}) := (others => 0);
    variable rec_seen    : bool_array({rec_range}) := (others => false);
    variable rec_ii      : int_array({rec_range}) := (others => 0);
    variable rec_count   : int_array({rec_range}) := (others => 0);

    -- The loop's II: the largest of the per-channel intervals. Zero if no
    -- channel has been fired twice, in which case there is nothing to report.
    function loop_ii(rec_ii : int_array) return integer is
      variable ii : integer := 0;
    begin
      for idx in rec_ii'range loop
        if rec_ii(idx) > ii then
          ii := rec_ii(idx);
        end if;
      end loop;
      return ii;
    end function;

    -- Whether every recurrence channel has passed 'tokens' of them, i.e.
    -- whether the activation has drained and its window can be closed.
    function drained(rec_count : int_array; tokens : integer) return boolean is
    begin
{drained_body}
    end function;

    -- Renders a measured II, which is only meaningful once it has been
    -- observed at all.
    function ii_image(ii : integer) return string is
    begin
      if ii > 0 then
        return integer'image(ii);
      end if;
      return "n/a";
    end function;

    -- Renders the average interval between control tokens, which needs more
    -- than one iteration to be defined.
    function ctrl_ii_image(iters : integer; start_cyc : integer;
                           last_cyc : integer) return string is
    begin
      if iters > 1 then
        return real'image(real(last_cyc - start_cyc) / real(iters - 1));
      end if;
      return "n/a";
    end function;

    -- Report a finished measurement window.
    procedure report_window(iters     : integer;
                            start_cyc : integer;
                            last_cyc  : integer;
                            rec_ii    : int_array;
                            complete  : boolean) is
    begin
      report "II_INSTRUMENT: loop=" & {name}'path_name &
             " drained=" & boolean'image(complete) &
             " depth={loop_depth}/{loop_max_depth}" &
             " II=" & ii_image(loop_ii(rec_ii)) &
             " IIctrl=" & ctrl_ii_image(iters, start_cyc, last_cyc) &
             " iterations=" & integer'image(iters) severity note;
    end procedure;
  begin
    if rising_edge(clk) then
      if rst = '1' then
        cycle       := 0;
        measuring   := false;
        start_cyc   := 0;
        last_cyc    := 0;
        iters       := 0;
        q_head      := 0;
        q_size      := 0;
        rec_last    := (others => 0);
        rec_seen    := (others => false);
        rec_ii      := (others => 0);
        rec_count   := (others => 0);
      else
        cycle := cycle + 1;

        -- The three control channels are processed in the order back-edge,
        -- exit, entry so that same-cycle collisions resolve correctly: within
        -- one activation the last back-edge may coincide with the exit (count
        -- it, then queue the activation), and at a seam that exit may coincide
        -- with the entry of the next (queue the old before counting the new).
        -- The entry and back-edge are the two inputs of the same control merge,
        -- so they can never fire in the same cycle. The recurrence channels are
        -- handled after all three, so that a token arriving in the same cycle
        -- as an exit still counts towards the activation that exit closes.

        -- Activation along the loop back-edge.
        if backedge_valid = '1' and backedge_ready = '1' then
          if measuring then
            last_cyc := cycle;
            iters    := iters + 1;
          end if;
        end if;

        -- Control leaving the loop. This fixes how many iterations the
        -- activation ran, and thus how many tokens its data owes, so it can be
        -- queued and waited for.
        if exit_valid = '1' and exit_ready = '1' then
          if measuring then
            -- Evict the oldest activation should the control have run further
            -- ahead of the data than the queue reaches. Its window is short of
            -- however much of it had yet to arrive, which is what
            -- 'drained=false' says.
            if q_size = QUEUE_DEPTH then
              report_window(q_iters(q_head), q_start(q_head), q_last(q_head),
                            rec_ii, false);
              rec_count := (others => 0);
              rec_seen  := (others => false);
              rec_ii    := (others => 0);
              q_head    := (q_head + 1) mod QUEUE_DEPTH;
              q_size    := q_size - 1;
            end if;

            q_iters((q_head + q_size) mod QUEUE_DEPTH) := iters;
            q_start((q_head + q_size) mod QUEUE_DEPTH) := start_cyc;
            q_last((q_head + q_size) mod QUEUE_DEPTH)  := last_cyc;
            q_size := q_size + 1;
          end if;
          measuring := false;
        end if;

        -- Activation from outside the loop (first entry or re-entry). Note that
        -- this only starts counting iterations again: the data of the
        -- activations before it is still being measured, and deliberately
        -- untouched here.
        if entry_valid = '1' and entry_ready = '1' then
          measuring := true;
          start_cyc := cycle;
          last_cyc  := cycle;
          iters     := 1;
        end if;

        -- One iteration's worth of the loop-carried dependency, per channel.
{_recurrence_measurement(num_recurrences)}
        -- Retire every activation whose data has drained, i.e. whose tokens
        -- every recurrence channel has now passed. Those tokens are charged to
        -- it, and the channels start the next activation afresh -- which is
        -- also what keeps the interval bridging two activations, an interval of
        -- neither, out of the measurement.
        while q_size > 0 and drained(rec_count, q_iters(q_head)) loop
          report_window(q_iters(q_head), q_start(q_head), q_last(q_head),
                        rec_ii, true);
          for idx in rec_count'range loop
            rec_count(idx) := rec_count(idx) - q_iters(q_head);
          end loop;
          rec_seen := (others => false);
          rec_ii   := (others => 0);
          q_head   := (q_head + 1) mod QUEUE_DEPTH;
          q_size   := q_size - 1;
        end loop;
      end if;
    end if;
  end process;
end architecture;
"""
