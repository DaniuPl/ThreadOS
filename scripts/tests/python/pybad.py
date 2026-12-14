"""What t_python runs to see a failing script reported: the traceback
has to name this file and the lines below, and python3 has to end with
code 1."""

print("weighing threads")


def weigh(knots, threads):
    return knots / threads


print(weigh(12, 3))
print(weigh(12, 0))
print("never printed")
