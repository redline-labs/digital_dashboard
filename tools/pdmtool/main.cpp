// pdmtool: a MoTeC PDM's configuration, from the .pdm file to the unit and back, without PDM Manager.
//
//   pdmtool check my.pdm
//   pdmtool flash my.pdm --channel pcan:0        the only verb that changes a unit
//   pdmtool pull --channel pcan:0 --out my.pdm
//
// What it reads off a unit is MoTeC's and the owner's, and stays out of the tree (dumps/ is ignored).
#include "pdmtool/program.h"

int main(int argc, char** argv) {
    return pdmtool::run(argc, argv);
}
