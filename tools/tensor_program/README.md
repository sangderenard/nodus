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

`turing/src/compiler/nodus_row_program.py` can write these tables from a supplied `FusedProgram`. The old forward
recorder is retained as comments.

## The signal graph

`turing/tools/signal_graph_to_nodus.py` retains the Spectral Analyzer demo topology: three sources, two delayed echoes,
a feedback ring, a mixer, nonlinear detector and limiter, a loudspeaker and a spectrum. The old forward-capture builder
is commented out. The script uses Spectral's GraphSolver to solve the fixed transfer coefficients, then builds one
native LLVM row through Turing's public compiler. The row accepts real and imaginary columns for the three live feeds
and the Fourier matrix. It returns the real and imaginary columns for each of the eleven computed nodes.

    python -B <turing>/tools/signal_graph_to_nodus.py --spectral-root <spectral-analyzer> --nodus-root <nodus> --output-dir <scratch>

Add `--headless-library <nodus_headless.dll>` to load the product in a detached Nodus graph and check it against
GraphSolver. The launcher still retains `-Stop` for the historical canvas.

Historical run on 2026-12-25, 512 samples a tick: 1,099 recorded steps, of them 242 on signals, became 20 tables (35 with the three sources, their states and the ends). Laid as
rows they stay within 2.4e-07 of the solver. About 0.86 ms a tick: twelve times faster than the signal at 48 kHz.

## Reset a baked matrix kernel

Lay `matrix_layout_reset` and connect a lossless 8-byte cable to its `layout revision` input. Send a
`uint64_t` revision at startup and whenever the network layout used to bake the matrix changes.
The row sends that revision on its `reset` output once per change, including the first revision.
Connect `reset` to the row or worker that prepares the replacement kernel for that revision.
Use the reset revision to associate the replacement with its matrix data. If the reset cable is
full, the row retries on a later tick and leaves subsequent revisions on the input cable.

## What the cables carry

`include/edge_samples.h`. A graph page shows it behind "Real data...", with a warning: signals as their waveform along the cable, other
packets as a ribbon of their values, and a little window for a cable that is clicked. Each ask copies the start of one packet from each
cable, five times a second at most; nobody asking, nothing is copied. An instance shows its own on its own machine. A linked one's come
only if it was started with `--share-samples LINK` (`--share-graph` shows the graph alone). Nothing a public front passes on is
answered: from outside the way is Meowdoku's `/api/nodus/edge-samples`, for signed-in people with Nodus access.
