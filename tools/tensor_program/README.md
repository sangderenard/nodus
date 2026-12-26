# Tensor programs as canvases

`nodus_tensor_program` lays a written program of tensor rows as an ordinary canvas: one table for each named step, a cable for each
value that goes from one to another. There is no compile. The rows are Nodus's own (`abstract_tensor.*`, products by Eigen), with
`tensor_constant` for what stays and `tensor_hold` for what is carried to the next tick.

    nodus_tensor_program <row library folder> <program.txt> save <out.canvas>
    nodus_tensor_program <row library folder> <program.txt> check [ticks]      against the program's own `answer` lines

    length <samples>
    constant <name> <rows> <columns> <values...>
    hold <name> <the table that gives its next value> <rows> <columns> <first values...>
    table <name> <postfix>       #constant, another table's name, hold!, + - * / @ and sqrt exp log sin cos tanh
    output <name>

`turing/src/compiler/nodus_row_program.py` writes such a program from any run of AbstractTensor code: it records the run as Turing's
dual IR, folds what does not depend on a feed into constants, and makes tables of the rest. It refuses by name what it cannot say.

## The signal graph

`run-signal-graph.ps1` (`-Lay` to write it again, `-Stop`). `turing/tools/signal_graph_to_nodus.py` runs Spectral's own `GraphSolver`
once on a small receiver: a radio carrier and a voice into an antenna, two echoes, a room, shelf and wall that feed each other, an
oscillator, mixer, detector and limiter (both non-linear), a loudspeaker and a spectrum. A complex signal of n samples is one tensor of
2 x n, in phase over quadrature; a complex weight is a 2 x 2 matrix in front of it and a delay a matrix behind it.

2026-12-25, 512 samples a tick: 1,099 recorded steps, of them 242 on signals, become 20 tables (35 with the three sources, their states and the ends). Laid as
rows they stay within 2.4e-07 of the solver. About 0.86 ms a tick: twelve times faster than the signal at 48 kHz.

## What the cables carry

`include/edge_samples.h`. A graph page shows it behind "Real data...", with a warning: signals as their waveform along the cable, other
packets as a ribbon of their values, and a little window for a cable that is clicked. Each ask copies the start of one packet from each
cable, five times a second at most; nobody asking, nothing is copied. An instance shows its own on its own machine. A linked one's come
only if it was started with `--share-samples LINK` (`--share-graph` shows the graph alone). Nothing a public front passes on is
answered: from outside the way is Meowdoku's `/api/nodus/edge-samples`, for signed-in people with Nodus access.
