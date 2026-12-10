// ---------------------------------------------------------------------------
// Usage
// ---------------------------------------------------------------------------

void Usage()
{
    std::printf(
        "ros esp - external overlay for ROS Legacy\n"
        "\n"
        "  rosep.exe [process] [--seconds N]\n"
        "\n"
        "  default process is ros64.exe. --seconds bounds the run, which is\n"
        "  what the scheduled-task launcher needs for a one-shot test.\n"
        "\n"
        "  F1    toggle the overlay\n"
        "  F2    characters / local player only\n"
        "  F3    hide the readout\n"
        "  F12   quit\n"
        "\n"
        "  --debug  log every classified character each second\n"
        "\n"
        "Needs elevation with SeDebugPrivilege. No driver, no injection.\n");
}
