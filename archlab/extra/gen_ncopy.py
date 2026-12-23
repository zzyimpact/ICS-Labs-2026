import io, os, sys

K   = int(os.environ.get("K", "16"))
OUT = os.environ.get("OUT", "archlab-handout/misc/ncopy.ys")
hdr = io.open("ncopy_header.txt", encoding="utf-8").read().rstrip("\n")

def block(d0, indent="\t"):
    """12 slots, copies+counts two elements.  Every load is two slots ahead of
    its first use and every cmov is two slots ahead of its consumer, so neither
    the load/use nor the cmov/use hazard can fire."""
    d1 = d0 + 8
    return [
        indent + "mrmovq %d(%%rdi), %%r10" % d0,
        indent + "mrmovq %d(%%rdi), %%r11" % d1,
        indent + "rmmovq %%r10, %d(%%rsi)" % d0,
        indent + "xorq %rcx, %rcx\t\t# mask0 = 0",
        indent + "andq %r10, %r10\t\t# CC from val0",
        indent + "cmovg %r9, %rcx\t\t# mask0 = 1 if val0 > 0",
        indent + "rmmovq %%r11, %d(%%rsi)" % d1,
        indent + "xorq %r8, %r8\t\t# mask1 = 0",
        indent + "andq %r11, %r11\t\t# CC from val1",
        indent + "cmovg %r9, %r8\t\t# mask1 = 1 if val1 > 0",
        indent + "addq %rcx, %rax\t\t# count += mask0",
        indent + "addq %r8, %rax\t\t# count += mask1",
    ]

L = []
L.append(hdr)
L.append("""# Do not modify this portion
# Function prologue.
# %rdi = src, %rsi = dst, %rdx = len
ncopy:
################################################################################""")
L.append("\txorq %rax, %rax\t\t# count = 0")
L.append("\tirmovq $1, %r9\t\t# the constant 1, hoisted out of every loop")
L.append("\tiaddq $-%d, %%rdx\t\t# rdx = len - %d, sets CC" % (K, K))
L.append("\tjge Main\t\t# len >= %d: taken, so it is predicted correctly" % K)
L.append("\tiaddq $%d, %%rdx\t\t# 0 <= len < %d: rdx = len" % (K, K))
L.append("\tjg HaveTail\t\t# len > 0: taken")
L.append("\tret\t\t\t# len <= 0 -> count = 0")
L.append("")
L.append("Main:")
for i in range(K // 2):
    L += block(16 * i)
L.append("\tiaddq $%d, %%rdi" % (8 * K))
L.append("\tiaddq $%d, %%rsi" % (8 * K))
L.append("\tiaddq $-%d, %%rdx\t\t# len -= %d, sets CC" % (K, K))
L.append("\tjge Main\t\t# taken while at least %d elements are left" % K)
L.append("\tiaddq $%d, %%rdx\t\t# rdx = 0..%d leftover elements" % (K, K - 1))
L.append("\tjg HaveTail\t\t# taken whenever something is left")
L.append("\tret")
L.append("")
L.append("HaveTail:")
L.append("\tiaddq $-2, %rdx\t\t# sets CC")
L.append("\tjge Tail2\t\t# at least 2 left: taken")
L.append("\tiaddq $2, %rdx\t\t# exactly 1 left")
L.append("\tjmp Tail1\t\t# unconditional jumps are predicted taken too")
L.append("")
L.append("Tail2:")
L += block(0)
L.append("\tiaddq $16, %rdi")
L.append("\tiaddq $16, %rsi")
L.append("\tiaddq $-2, %rdx\t\t# sets CC")
L.append("\tjge Tail2")
L.append("\tiaddq $2, %rdx\t\t# 0 or 1 left")
L.append("\tjg Tail1\t\t# taken when one element is left")
L.append("\tret")
L.append("")
L.append("Tail1:")
L.append("\tmrmovq (%rdi), %r10")
L.append("\txorq %rcx, %rcx")
L.append("\trmmovq %r10, (%rsi)\t# two slots after the load: no load/use stall")
L.append("\tandq %r10, %r10")
L.append("\tcmovg %r9, %rcx")
L.append("\trrmovq %rax, %rax\t# spacer: keeps the cmov two slots from its consumer")
L.append("\taddq %rcx, %rax")
L.append("\tret")
L.append("")
L.append('# In grader, we will add a "trap: jmp trap" here, which traps your program in an')
L.append("# infinite loop. Thus your function should always return instead of falling")
L.append("# through till the end of the source code :)")

io.open(OUT, "w", encoding="utf-8").write("\n".join(L) + "\n")
print("generated %s with K=%d" % (OUT, K))
