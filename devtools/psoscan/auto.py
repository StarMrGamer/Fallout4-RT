"""auto <Data folder> <out: f4rhi_pso_plan.bin> [--jobs N]

Scan and plan in one step: what F4RHI_PSOPLAN_CMD is meant to run when the DLL finds no plan for the game data in
place (rhi/native/n11_plan.h). The scan file is written beside the plan (<plan>.scan). Both are derived from the
user's game files."""
from . import plan, scan


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2
    scan_file = argv[2] + ".scan"
    code = scan.main(["scan", argv[1], scan_file] + argv[3:])
    if code:
        return code
    return plan.main(["plan", argv[1], scan_file, argv[2]])
