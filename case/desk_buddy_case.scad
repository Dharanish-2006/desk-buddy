// Desk Buddy case (original design). Units: mm.
// MEASURE YOUR PARTS and change these numbers before printing.
part = "both";            // "shell", "back", "both" or "view"

// 1.3" 240x240 ST7789 colour module (board 27.8 x 39.2, picture 23.4 x 23.4)
pcb_w   = 27.8;  pcb_h   = 39.2;  // screen circuit board
glass_w = 26.6;  glass_h = 29.7;  // screen glass, with a little clearance
win     = 23.8;                   // square opening for the picture
win_top = 7;                      // board's top edge to the top of the picture: MEASURE THIS
touch_w = 16;    touch_d = 12;    // TTP223 board
esp_w   = 18.4;  esp_l   = 22.8;  // ESP32-C3 SuperMini board
usb_w   = 11;    usb_h   = 5.5;   // hole for the USB-C plug
fit     = 0.25;                   // gap between back plate and shell

wall = 2.4;  in_w = 36;  in_h = 44;  in_d = 32;  r = 5;
out_w = in_w + 2*wall;  out_h = in_h + 2*wall;  depth = wall + in_d;
pcb_z = wall + 3;                      // bottom edge of the screen board
win_z = pcb_z + pcb_h - win_top - win/2;  // centre of the picture
$fn = 48;

// rounded rectangle in the X-Z plane, running along +Y
module rbox(w, h, d, rad) {
  translate([0, 0, h/2]) rotate([-90, 0, 0]) linear_extrude(d)
    offset(r = rad) square([w - 2*rad, h - 2*rad], center = true);
}
// box centred in X and Z, running from y0 to y1
module slot(w, h, z, y0, y1) { translate([-w/2, y0, z - h/2]) cube([w, y1 - y0, h]); }

module shell() {
  difference() {
    rbox(out_w, out_h, depth, r);
    translate([0, wall, wall]) rbox(in_w, in_h, in_d + 1, r - wall);
    slot(win, win, win_z, -1, wall + 1);                            // screen opening
    slot(glass_w, glass_h, win_z + win/2 + 1.6 - glass_h/2, wall - 1.6, wall + 0.01);  // glass pocket
    slot(18, 4, pcb_z + pcb_h - 2, wall - 1.6, wall + 0.01);        // room for the pin solder
    translate([-touch_w/2, depth/2 - touch_d/2, wall + in_h - 0.01])
      cube([touch_w, touch_d, 1.21]);                               // thin touch spot
    translate([0, depth/2, out_h - 0.4]) cylinder(d = 8, h = 1);    // mark on the roof
  }
  // ledge the screen board stands on
  translate([-pcb_w/2, wall - 0.01, pcb_z - 1.5]) cube([pcb_w, 4, 1.5]);
  // two rails that hold the ESP32 board
  for (s = [-1, 1])
    translate([s*(esp_w/2 + 0.6) - 0.6, depth - esp_l, wall - 0.01]) cube([1.2, esp_l - 4, 2]);
}

module back() {
  difference() {
    union() {
      rbox(out_w, out_h, 2, r);                                     // outer plate
      translate([0, -3, wall + fit]) rbox(in_w - 2*fit, in_h - 2*fit, 3.01, r - wall);
    }
    translate([0, -4, wall + 1.6]) rbox(in_w - 4, in_h - 3.2, 4, 1); // hollow the lip
    slot(esp_w + 3, 8, wall + 3, -4, 0);                            // clear the board
    slot(usb_w, usb_h, wall + 2.8, -4, 3);                          // USB-C hole
  }
}

// each part is laid flat, ready to print
if (part == "shell" || part == "both") translate([0, 0, 0]) rotate([90, 0, 0]) shell();
if (part == "back"  || part == "both") translate([out_w + 8, 0, 2]) rotate([-90, 0, 0]) back();
if (part == "view") { shell(); translate([out_w + 10, depth, 0]) back(); }
