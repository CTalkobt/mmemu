#!/usr/bin/env python3
"""Make the simulation sources in WORKDIR from mega65-core (src/vhdl):
gs4510_trace.vhdl  gs4510.vhdl plus a process that logs every clock to cputrace.txt
tb.vhdl            cpu_only.vhdl's top level with generic SPEED (1, 2, 3 = 3.5 MHz, 40),
                   HYPPO RAM from hyppo.bin, the real HYPPO entry, a phi clock and
                   tbtrace.txt (instruction strobe, PC, opcode) every clock
                   with "irq": IRQ and NMI driven from irq.txt (see irqgen.py)
usage: setup.py MEGA65_CORE WORKDIR [iomode] [irq]   (iomode 11 for MEGA65 I/O)"""
import os, shutil, sys
core, work = sys.argv[1], sys.argv[2]
iomode = sys.argv[3] if len(sys.argv) > 3 else None
irq = len(sys.argv) > 4 and sys.argv[4] == "irq"
V = os.path.join(core, "src/vhdl")
here = os.path.dirname(os.path.abspath(__file__))
os.makedirs(work, exist_ok=True)
shutil.copy(os.path.join(here, "shadowram-sim.vhdl"), work)

s = open(os.path.join(V, "gs4510.vhdl")).read()
fields = ["processor_state'image(state)", "integer'image(to_integer(reg_pc))",
          "integer'image(to_integer(cpuspeed_internal))", "std_logic'image(phi_internal)",
          "std_logic'image(phi_pause)", "std_logic'image(proceed)",
          "std_logic'image(is_pending_dma_access_lower_latched)",
          "std_logic'image(memory_access_read_next)", "std_logic'image(memory_access_write_next)",
          "integer'image(to_integer(memory_access_address_next))",
          "std_logic'image(phi_add_backlog)", "integer'image(phi_new_backlog)",
          "integer'image(pending_dma_target)", "integer'image(to_integer(audio_dma_tick_counter))"]
body = "\n".join(("      write(l, string'(\" \")); " if i else "      ") + "write(l, %s);" % f
                 for i, f in enumerate(fields))
trace = '''  -- (simulation trace) one line per clock: state pc speed phi pause proceed
  -- dmafree rd wr addr backlog_add backlog_new dma_target dma_fetches
  trace_p: process(clock)
    file tf : text open write_mode is "cputrace.txt";
    variable l : line;
  begin
    if rising_edge(clock) then
%s
      writeline(tf, l);
    end if;
  end process;

end Behavioural;
''' % body
i = s.rindex("end Behavioural;")
open(os.path.join(work, "gs4510_trace.vhdl"), "w").write(s[:i] + trace + s[i + len("end Behavioural;"):])

t = open(os.path.join(V, "cpu_only.vhdl")).read()
def sub(old, new):
    global t
    assert old in t, old
    t = t.replace(old, new, 1)
sub("entity cpu_only is\n\nend cpu_only;", "entity cpu_only is\n  generic (SPEED : integer := 40);\nend cpu_only;")
sub("signal no_hyppo : std_logic := '1';", "signal no_hyppo : std_logic := '0';")
if iomode:
    sub("signal viciii_iomode : std_logic_vector(1 downto 0) := (others => '0');",
        'signal viciii_iomode : std_logic_vector(1 downto 0) := "%s";' % iomode)
i = t.index("  main : process is"); j = t.index("end simulation_top_level;")
t = t[:i] + '''  hyppo_p : process(clock41)
    type hrom_t is array(0 to 16383) of std_logic_vector(7 downto 0);
    impure function load return hrom_t is
      type charfile is file of character;
      file f : charfile open read_mode is "hyppo.bin";
      variable r : hrom_t := (others => x"00");
      variable c : character;
      variable i : integer := 0;
    begin
      while not endfile(f) and i <= 16383 loop
        read(f, c);
        r(i) := std_logic_vector(to_unsigned(character'pos(c), 8));
        i := i + 1;
      end loop;
      return r;
    end function;
    variable hrom : hrom_t := load;
  begin
    if rising_edge(clock41) then
      hyppo_rdata <= hrom(to_integer(unsigned(hyppo_address_out)));
    end if;
  end process;

  speed_p : process is
  begin
    if SPEED = 40 then
      speed_gate <= '0'; fast_key <= '0';
    else
      speed_gate <= '1'; fast_key <= '1';
      if SPEED = 1 then vicii_2mhz <= '1'; viciii_fast <= '0'; viciv_fast <= '0';
      elsif SPEED = 2 then vicii_2mhz <= '0'; viciii_fast <= '0'; viciv_fast <= '0';
      else vicii_2mhz <= '0'; viciii_fast <= '1'; viciv_fast <= '0'; end if;
    end if;
    wait;
  end process;

  main : process is
    file tf : text open write_mode is "tbtrace.txt";
    variable l : line;
    variable n : integer := 0;
@IRQDECL@  begin
@IRQINIT@    loop
      clock162 <= not clock162;
      if clock162 = '1' then
        clock81 <= not clock81;
        if clock81 = '1' then
          clock41 <= not clock41;
          if clock41 = '0' then
            -- the rising edge of clock41: phi pulses for ~1, 2 and 3.5 MHz
            n := n + 1;
            if n mod 41 = 0 then phi_1mhz <= '1'; else phi_1mhz <= '0'; end if;
            if n mod 20 = 0 then phi_2mhz <= '1'; else phi_2mhz <= '0'; end if;
            if n mod 12 = 0 then phi_3mhz <= '1'; else phi_3mhz <= '0'; end if;
            if n = 16 then reset <= '1'; end if;
            write(l, std_logic'image(monitor_instruction_strobe));
            write(l, string'(" ")); write(l, integer'image(to_integer(monitor_instructionpc)));
            write(l, string'(" ")); write(l, integer'image(to_integer(monitor_opcode)));
            write(l, string'(" ")); write(l, integer'image(to_integer(cpuspeed)));
            writeline(tf, l);
@IRQCLK@          end if;
        end if;
      end if;
      wait for 1 ns;
    end loop;
  end process;

''' + t[j:]
irqdecl = """    -- irq.txt: lines "arm kind release": at the instruction strobe of PC arm,
    -- kind 0 holds IRQ low until the strobe of PC release, kind 1 pulls NMI
    -- low for 8 clocks
    type pcs_t is array(0 to 255) of integer;
    variable arm, kind, rel : pcs_t := (others => -1);
    variable cnt : integer := 0;
    variable nmi_n : integer := 0;
    variable il : line;
    variable v : integer;
    file irqf : text;
"""
irqinit = """    file_open(irqf, "irq.txt", read_mode);
    while not endfile(irqf) loop
      readline(irqf, il);
      read(il, v); arm(cnt) := v; read(il, v); kind(cnt) := v; read(il, v); rel(cnt) := v;
      cnt := cnt + 1;
    end loop;
"""
irqclk = """            if nmi_n > 0 then
              nmi_n := nmi_n - 1;
              if nmi_n = 0 then nmi <= '1'; end if;
            end if;
            if monitor_instruction_strobe = '1' then
              for k in 0 to cnt - 1 loop
                if to_integer(monitor_instructionpc) = arm(k) then
                  if kind(k) = 0 then irq <= '0'; else nmi <= '0'; nmi_n := 8; end if;
                end if;
                if kind(k) = 0 and to_integer(monitor_instructionpc) = rel(k) then irq <= '1'; end if;
              end loop;
            end if;
"""
for k, v in (("@IRQDECL@", irqdecl), ("@IRQINIT@", irqinit), ("@IRQCLK@", irqclk)):
    t = t.replace(k, v if irq else "")
open(os.path.join(work, "tb.vhdl"), "w").write(t)
srcs = ["gs4510_trace.vhdl"] + [os.path.join(V, f) for f in ("neotrng.vhdl", "fast_divide.vhdl",
        "multiply32.vhdl", "shifter32.vhdl", "divider32.vhdl")] + ["shadowram-sim.vhdl",
        os.path.join(V, "ghdl_ram36x1k.vhdl"), "tb.vhdl"] + [os.path.join(V, f) for f in
        ("cputypes.vhdl", "debugtools.vhdl", "victypes.vhdl")]
open(os.path.join(work, "sources.txt"), "w").write(" ".join(srcs) + "\n")
