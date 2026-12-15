library IEEE;
use IEEE.STD_LOGIC_1164.ALL;
use ieee.numeric_std.all;
use std.textio.all;

-- Simulation chip RAM: 384 KB, loaded from "chipram.bin" (raw bytes from $00000)
entity shadowram is
  port (ClkA : in std_logic;
        addressa : in integer range 0 to 1048575;
        wea : in std_logic;
        dia : in unsigned(7 downto 0);
        writes : out unsigned(7 downto 0);
        no_writes : out unsigned(7 downto 0);
        doa : out unsigned(7 downto 0);
        ClkB : in std_logic;
        addressb : in unsigned(19 downto 0);
        dob : out unsigned(7 downto 0)
        );
end shadowram;

architecture Behavioral of shadowram is
  type ram_t is array (0 to 393215) of unsigned(7 downto 0);
  impure function load return ram_t is
    type charfile is file of character;
    file f : charfile open read_mode is "chipram.bin";
    variable r : ram_t := (others => x"00");
    variable c : character;
    variable i : integer := 0;
  begin
    while not endfile(f) and i <= 393215 loop
      read(f, c);
      r(i) := to_unsigned(character'pos(c), 8);
      i := i + 1;
    end loop;
    return r;
  end function;
  shared variable ram : ram_t := load;
  signal write_count : unsigned(7 downto 0) := x"00";
  signal no_write_count : unsigned(7 downto 0) := x"00";
begin
  writes <= write_count;
  no_writes <= no_write_count;
  process(ClkA)
  begin
    if rising_edge(ClkA) then
      if wea /= '0' then
        write_count <= write_count + 1;
        if addressa <= 393215 then ram(addressa) := dia; end if;
      else
        no_write_count <= no_write_count + 1;
      end if;
      if addressa <= 393215 then doa <= ram(addressa); else doa <= x"00"; end if;
    end if;
  end process;
  process(ClkB)
  begin
    if rising_edge(ClkB) then
      if to_integer(addressb) <= 393215 then dob <= ram(to_integer(addressb)); end if;
    end if;
  end process;
end Behavioral;
