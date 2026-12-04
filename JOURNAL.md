---
title: "Music Player"
github: ""
description: "An ESP32 based MP3 Player, because i like music "
created_at: "2026-12-02"
total_time: "11h"
---

# December 3, 2026: Made the KiCad schematics and Readme and BOM!!
<!-- fabricate:entry 4521 -->

So today i made The schematics, and honestly i didnt know how to use KiCAD at all, last time i made this I even avoided kicad and just made the wiring diagram inside wokwi which turned out to be very ugly ToT.

I opened up KiCAD and was very bamboozled about what to do so it took some time and tutorial hopping to know the basics and shortcuts and rules.


![](https://fabricate.hackclub-assets.com/8a776a5288527d1d0a082a410d71bb74069d654150300d7fb9858a95591b05e4/image-png/Screenshot%202026-12-03%20151641.png)

So blank, but i locked in and was determined to get this done in one sitting!
and BOOM!
![](https://fabricate.hackclub-assets.com/d0bc0577353786d8660bbc2853f18b09a67e0a9bb9c71e3bec3b44f26ac7040e/image-png/Screenshot%202026-12-03%20181558.png)
Very proud!
Then i went on to write the readme and BOM, this was a past project of mine that i never got to submit so the BOM was basically already made!
That goes for the CAD model aswell!
*NOTE: The CAD Model was made like last month but has not been shipped to any YSWS or anything and was made completely by me so im just using that!*
It was pretty fun to learn KiCAD honestly i mean its very intimidating to look at but working on it was pretty straightforward nothing too crazy.
Now the next half is to write the code for it. 
That will be done till tomorrow, i will be taking the help of a tutorial but will be writing myself and adding/changing things to make it mine!
That is all for today

**Total time spent: 3h**

# December 4, 2026: Firmware update!!
<!-- fabricate:entry 4645 -->

Finally after a VERY long session 😭 ITS DONE!!(and tested to some degree)
Ive sat from like 7AM till 3PM holy moly.
Let me break it down what happened:
## Part-1: SD card playback with basic display.
- First goal was to have it power on and load the first mp3 it found on the sd card and play it with something showing it on the OLED.
- scanSD() mounts the card, collects root .mp3 files and insertion sorts them (I just learned insertion and bubble sort in uni lol).
- startTrack() open a file and restart the decoder.
- stepTrack() moves 1 step +- with wraparound and skips file that cnat be opened.
- drawPlayer() shows the title characters, track number and a progress line.
- drawScreen() sends the whole frame to oled.display()

## Part-2: Physical controls and UI.
- encoderISR() decodes quadrature with a 16 entry table in DRAM. handleEncoder() divides the edge count by ENC_TRANSITIONS, which gives one detent equalling one step.
- and then for the buttons handleButton() debounces for 25ms. so a click acts immediately and a hold of 650 ms opens the menu or goes back, and turning while pressed skips tracks and cancels the click.
- and volume controls and menus.

## Part-3: Bluetooth, battery percent and smoothness.
- startBluetooth() sets up A2DP sink and AVRCP metadata.(i genuinely didnt know what all this was before writing the code ToT).
- switchMode() well switches the modes from MP3 to bluetooth. oh also setup() reads the saved mode so even after switching mode and coming back to SD card playback you start from where you left off. 
- updateBattery() takes one ADC reading per pass, applies a low pass filter and 2-point hysteresis. then drawBattery() shows four bars depending on the battery level or ? serial t prints the raw numbers. 

That is all, i coded part 1 and most of part 2 and part 3 myself, but there were things taht i didnt know about like how would i connect bluetooth and other issues along that way for which i had to take the help of AI but i can confidently say that i am now in a position where i can now write this myself. so thats a good thing, while only the first load part could be simulated online i could only test most of part 1 only but i do think that its going to be alright. 
will ship now and get to building !!
![](https://fabricate.hackclub-assets.com/2be3d8cbaf1df4811dc670c03581a7ba8eedc01efc12d0eeac441468f12ffb03/image-png/image.png)

**Total time spent: 8h**
