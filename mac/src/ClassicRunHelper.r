/* ClassicRunHelper: one 'cdev' file holding the INIT and the control panel. */

#include "Retro68.r"
#include "Dialogs.r"
#include "Finder.r"
#ifdef SYSTEM6
#include "icons6.r"     /* the Mac Plus alone, in System 6 style */
#else
#include "icons.r"      /* framed with a slider, in System 7 style */
#endif

type 'INIT' { RETRO68_CODE_TYPE };
type 'cdev' { RETRO68_CODE_TYPE };

/* The INIT stays resident: it must load into the system heap, locked. */
resource 'INIT' (128, sysheap, locked) {
    dontBreakAtEntry, $$read("CRHInit.flt");
};

resource 'cdev' (-4064, purgeable) {
    dontBreakAtEntry, $$read("CRHcdev.flt");
};

/* Ask INIT 31 to grow the system heap: code (~10 KB) + state and two 4.6 KB
 * transfer buffers (~12 KB), with room to spare. */
data 'sysz' (0) {
    $"0000C000"                 /* 48 KB: at 32 KB only ~700 bytes stayed free */
};

/* settings: listen, launch received applications */
data 'CRHp' (128, purgeable) {
    $"0101"
};

resource 'mach' (-4064) {
    0xFFFF, 0                   /* every machine */
};

resource 'nrct' (-4064) {
    { {-1, 87, 255, 322} }      /* the standard control panel area */
};

resource 'DITL' (-4064) {
    {
        {14, 100, 32, 316}, CheckBox { enabled, "Listen over AppleTalk" },
        {36, 100, 54, 316}, CheckBox { enabled, "Launch received applications" },
        {64, 100, 128, 316}, StaticText { disabled,
            "Files are saved in the \"CRH Files\" folder on the startup disk. "
            "Applications are launched only from the Finder." },
        {136, 100, 236, 316}, StaticText { disabled, "" },
        {238, 100, 254, 316}, StaticText { disabled, "ClassicRunHelper 1.0" }
    }
};

/* Finder/Control Panel icon */
resource 'BNDL' (-4064) {
    'CRHr', 0,
    {
        'ICN#', { 0, -4064 },
        'FREF', { 0, -4064 }
    }
};

resource 'FREF' (-4064) {
    'cdev', 0, ""
};

data 'CRHr' (0, "Owner resource") {
    $"00"
};
