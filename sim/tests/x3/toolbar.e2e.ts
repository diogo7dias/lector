import { toolbarTests } from '../shared/toolbar.ts';

// X3: the 528x792 panel; the sheet's band is y 575-792.
toolbarTests({ width: 528, bandY: 600, bandH: 190, pageH: 570 });
