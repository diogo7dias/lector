import { toolbarTests } from '../shared/toolbar.ts';

// X4: the 480x800 panel; the sheet's band is y 583-800.
toolbarTests({ width: 480, bandY: 590, bandH: 210, pageH: 580 });
