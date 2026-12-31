# SAT-synth

Synthesis of short straight-line Boolean programs for partial Boolean functions, together with proofs that no shorter program exists. The solver, the reference-program builder and the lower-bound encoder all talk about the same programs.

## Language

### Programs

**Program**:
A straight-line sequence of **Instructions**, each reading only earlier **Sources**, together with a **Source** for every **Output**. The circuit-complexity literature calls this a circuit.
_Avoid_: circuit, gate network, rule

**Instruction**:
One step of a **Program**. It reads **Sources** and defines a new **Source**.
_Avoid_: node, temporary, wire, step

**Gate**:
An **Instruction** that applies an **Operator** to two **Sources**.
_Avoid_: gate for a **Lookup table** or for any **Instruction**

**Lookup table**:
An **Instruction** that computes any function of three **Sources**, given as an 8-bit table.
_Avoid_: LOP3, ternary op, table (alone)

**Operator**:
AND, XOR or OR, the three functions a **Gate** can apply. NOT is not an **Operator** but the **Gate** XOR(1, x).
_Avoid_: operation

**Source**:
A value an **Instruction** or **Output** can read: the constant 1, an **Input**, or an earlier **Instruction**.
_Avoid_: wire, signal

**Input**:
One input bit of the **Function**.

**Output**:
One result bit of the **Function**. A **Program** binds each **Output** to a **Source**, which may also be an **Input** or the constant.

**Length**:
The number of **Instructions** in a **Program**.
_Avoid_: size, instructions (as a count)

**Instruction budget**:
The **Length** the solver searches at, the **Dataset**'s default unless overridden. The **Canonical form** of a solution can be shorter: it drops unread **Instructions**, which a solution can have if there are **Assumptions**, and folds copies into **Lookup tables**.
_Avoid_: instructions (as a count)

### Examples

**Example**:
One assignment of all **Inputs**, together with the expected value of each **Output**.
_Avoid_: row, point, sample, test case, minterm

**Don't-care**:
An **Output** of an **Example** whose value the **Program** may choose freely. An input assignment that is not in the **Dataset** is not an **Example** at all.

**Basis**:
The **Examples** a search is currently held to.

**Counterexample**:
An **Example** that a candidate **Program** gets wrong. It joins the **Basis**.

### Datasets

**Dataset**:
A named description of a problem: its **Input** and **Output** counts, a default number of **Instructions**, and its **Examples**, listed or given by a **Quantified specification**.
_Avoid_: config, configuration, problem specification

**Quantified specification**:
A definition of a **Dataset**'s **Examples** by quantifiers over a domain instead of a list.
_Avoid_: spec (alone)

**Function**:
The partial Boolean function a **Dataset** describes. Two **Datasets** can describe the same **Function**.
_Avoid_: target, truth table

**Restriction**:
The **Function** obtained from another by fixing one **Input** to a constant and dropping it.

**Materialized**:
Said of a **Dataset** whose **Examples** are all enumerated. A **Dataset** too large for that is checked symbolically against its **Quantified specification**.

**Cellular automaton dataset**:
A **Dataset** whose **Function** is one cell's next state, computed from its neighbourhood.

**Compressed variant**:
A **Cellular automaton dataset** whose **Inputs** are pre-counted column sums of the neighbourhood plus the centre cell, instead of the cells themselves.

### Starting points

**Assumption**:
An **Instruction** or an **Output** binding fixed in advance for the solver. A complete set of **Assumptions** is a **Program**, which the solver only checks.

**Reference program**:
A complete **Program** built by a known construction, such as a hand-written **Program** of **Gates** for a cellular automaton or a DNF, instead of by search. It is the usual starting point for **Post-processing**.
_Avoid_: assumptions, known circuit

### Lower bounds

**Lower bound**:
A **Length** below which no **Program** computes a given **Function**, shown by a **Refutation** of every smaller **Length**.

**Refutation**:
A computation that ends with "no **Program** of **Length** m computes the **Function**": a SAT solver's UNSAT answer, or an exhaustive search that finds none.

**Support**:
In the exhaustive search, a set of **Sources** that the **Gates** still to come may read. Their values determine the **Output** on every **Example**.

**Minimal**:
Said of a **Program** whose **Length** equals a proven **Lower bound**.
_Avoid_: optimal, smallest, minimized, for **Programs** only believed to be short

### Post-processing

**Post-processing**:
Local search that rewrites a correct **Program** into one with a better **Score metric** value. It shortens a **Program**; only a **Lower bound** can show that the result is **Minimal**.
_Avoid_: optimization, minimization

**Candidate**:
A single-step rewrite of a **Program**. A **Candidate** that a **Counterexample** disproves is rejected, not refuted.

**Observable**:
Said of a **Source** on an **Example** when complementing its value there changes an **Output** that is not a **Don't-care**.

**Generator**:
A kind of rewrite that produces **Candidates**.
_Avoid_: generator for building a **Dataset**'s **Examples**

**Window**:
A group of connected **Instructions** of which only the root is read from outside the group.
_Avoid_: nodes

**Score metric**:
One measure of a **Program**, smaller being better. **Programs** are compared on a list of them, in order.

**Canonical form**:
The one way to write a **Program** that it shares with every **Program** differing only in **Instruction** order, operand order, duplicate **Instructions**, unread **Instructions**, or an AND or OR of a **Source** with itself.
