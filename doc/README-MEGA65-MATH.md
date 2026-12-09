# MEGA65 Math Accelerator

The MEGA65 math accelerator (`gs4510.vhdl`, `fast_divide.vhdl`) multiplies
and divides two 32-bit numbers. mmsim's `Mega65MathDevice` covers
`$D768`-`$D77F`, the random number generator (`$D7EF`, `$D7FE`) and the cycle
counters (`$D7F2`-`$D7F9`). It computes at once; the hardware's divider takes a
few clocks (`$D70F` bit 7, DIVBUSY, which mmsim always reads as 0).

## 1. Memory Map

| Address | Register | Description |
|---------|----------|-------------|
| `$D768-$D76F` | `DIVOUT`  | `MULTINA / MULTINB` as 32.32 fixed point: `$D768-$D76B` the fraction, `$D76C-$D76F` the whole part (read-only) |
| `$D770-$D773` | `MULTINA` | First input: multiplicand and dividend |
| `$D774-$D777` | `MULTINB` | Second input: multiplier and divisor |
| `$D778-$D77F` | `MULTOUT` | 64-bit product `MULTINA * MULTINB` (read-only) |

All multi-byte registers are little-endian. There are no separate divider
inputs: an earlier mmsim had them at `$D760`/`$D764`, which the hardware does
not.

## 2. Operation

Each write to `$D770`-`$D777` recomputes the product and restarts the
divider with the inputs as they are then.

### 2.1 Multiplication

Write the factors to `MULTINA` and `MULTINB`; the 64-bit product is in
`MULTOUT`.

### 2.2 Division

Write the dividend to `MULTINA` and the divisor to `MULTINB`; `DIVOUT` holds
the quotient as 32.32 fixed point. There is no remainder register.

- **A zero divisor is ignored**: the restart is dropped, so `DIVOUT` keeps the
  last result.
- **Rounding**: the divider is not a long division. It runs six Goldschmidt
  steps on 68-bit fixed-point numbers, rounding at each step, so the result is
  usually the rounded quotient. Sometimes it is one more than the truncated
  quotient even when that is not the nearest: `2 / 3` is `$0.AAAAAAAB`, and
  `$FFFFFFFF / 1` is `$FFFFFFFE.FFFFFFFF`. mmsim follows the VHDL bit for bit
  (checked against a model of `fast_divide.vhdl` on 3000 random inputs), as
  BASIC 65's floating point code depends on it.
