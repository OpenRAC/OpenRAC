# Where calls and addresses go

A name in the decompilation's C does not always say which function a call reaches. One C can stand
for several copies of a function: one in each level, or two in one level. The copies can call
different functions and read different data. The disc's own code knows, so the translator asks it.

## The files

Each version has a folder in [games/](games). A build without a disc reads these files. A build
with one makes `links.tsv` again and stops when it differs.

| File | |
|---|---|
| `links.tsv` | What each call reaches, for every function with more than one copy. Made from the disc. Do not edit |
| `addresses.tsv` | The addresses that the search at run time got wrong (`address_proof.py --write`), and the globals that the decompilation names wrong (`--is FUNCTION C DISC`) |
| `differences.tsv` | The calls of our C that are not the disc's, each with the reason it is right |

## In the generated C

| Form | Meaning |
|---|---|
| `func_X(...)` | every copy calls the same function |
| `openrac_link(places, n)` | one copy in each level: the place for the level that is loaded |
| `openrac_link_copy(places, to, n, self)` | several copies in one level: the copy that runs chooses |

Older forms (`openrac_folded_call`, `openrac_code_in_copy` and others) search the code at run time.
They are left where a function has no place of its own or the map has no answer.

## The proofs

| Proof | What it compares | Needs |
|---|---|---|
| [link_proof.py](translator/proof/link_proof.py) | every call of every copy with the disc's calls | nothing (ctest `<id>_link_proof`); sees more with the disc |
| [address_proof.py](translator/proof/address_proof.py) | every address in the C, through the port's own runtime, with the ones the code makes | the disc |
| [argument_proof.py](translator/proof/argument_proof.py) | every argument that a call in the C leaves out: whether the disc's code sets it | the disc |
| [run_proof.py](translator/proof/run_proof.py) | every function run next to the disc's code: calls, arguments, result, memory | the disc |
| [tree_compare.py](translator/proof/tree_compare.py) | two translations: same bytes, or same machine code | nothing |

The run proof makes up its arguments and memory, so it does not reach every instruction ("same in
part"). Translate with `--ps2-floats` for it: then a difference in a float is not only a last bit.
Its other known kinds of difference are in the tool's own text.

## When the decompilation or a table changes

```sh
G=port/game/rac1-pal
python3 port/trespasser/translate.py --game $G/hostgen.json --source games/rac1/decomp --out OUT \
    --retail-image DISC.iso --links-out port/trespasser/games/rac1-pal/links.tsv --program-out OUT.program
python3 port/trespasser/translate.py --game $G/hostgen.json --source games/rac1/decomp --out OUT --retail-image DISC.iso
python3 port/trespasser/translator/proof/link_proof.py --game $G/hostgen.json --program OUT.program --image DISC.iso OUT
python3 port/trespasser/translator/proof/address_proof.py --game $G/hostgen.json --program OUT.program --image DISC.iso OUT
```

Do the same after a new `wrap` row in `libraries.tsv`. For rac3 also write `asm_interface.json` again
(`--asm-interface-out`), for the main program and `mp/`.

The link proof does not see two calls that changed places in one function. For that, play the regress
routes with the old and the new build (`port/tools/regress`), or read the run proof.

A new line from the link proof is a wrong call until you know why it is not. Then it goes into
`differences.tsv` with that reason.

A line from the argument proof is a wrong argument, unless the code puts the same value there. The right
argument goes into `hostgen.json` `arguments_left_out`.
