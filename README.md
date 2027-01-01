# Pro2vWii + c2w decomp

Pro2vWii is an Aroma WUPS plugin that allows you to use any [Bloopair](https://github.com/GaryOderNichts/Bloopair) compatible 
controller in the Wii U's Wii mode (well, except for the DS3). This repo also includes a partial decompilation of cafe2wii, the small program that handles turning your Wii U into a Wii. Pro2vWii's patches are included on top of the source.

## What's a GitHub I just want to use my controller

Grab `pro2vwii.wps` from the [Releases tab](../../releases) and put it in `wiiu/environments/aroma/plugins/` on your SD card. Pair your controller with Bloopair in Wii U mode first, then start Wii Mode like you always do. Pro2vWii copies the pairing over for you.


## Compiler & where to get it

Nintendo used GCC 4.1.1 with `-O2 -mbig-endian -mcpu=arm1026ej-s -mthumb-interwork -msoft-float -fno-builtin -std=gnu99` for cafe2wii. You'll have to build it (the compiler) from source if you want to build a c2w image. Fortunately for you, I included a script that can do it for you! just run `tools/build-gcc411.sh` (Linux only)


## Ok but, how does this even work?

When you start Wii Mode, the Wii U runs cafe2wii (c2w). It shuts down the Wii U side, sets the hardware up like a Wii, and boots IOS, the system that runs the Wii's Bluetooth.

1. The plugin copies your Bloopair pairings to the Wii side, then makes the Wii U load our c2w instead of Nintendo's. This only lasts for that one launch
2. Our c2w does everything the normal one does, but it also slips a driver into IOS right before booting it. No cIOS needed.
3. The driver sits between the Wii and its Bluetooth chip. It talks to your controller and tells the Wii it's a Wii Remote with a Classic Controller plugged in.

Some games don't support the Classic Controller. Hold L + R + Minus for about a second to switch to a sideways Wii Remote, and do it again to switch back.

Every controller borrows the spot of a Wii Remote that's synced to your Wii Mode. If you have less than 4 synced, Pro2vWii adds fake ones to the list. You need 1 Wii Remote paired to start, tho.

Starting a game from the Wii Menu loads a new IOS. Pro2vWii puts the driver back in when that happens, but it doesn't know every IOS yet, so some games (like Wii Sports) still won't see your controller.

## Why hasn't this been done before?

Because it's a pain in the ass.

- Aroma and Bloopair are gone the second Wii Mode starts, so you can't just use a normal plugin. The driver has to get in while the console is turning into a Wii.
- There is no source code for any of this, and barely any documentation. c2w, IOS, and Nintendo's Bluetooth module all had to be reverse engineered from the raw binaries.
- If you get anything wrong, you get a black screen. No error message, just a black screen. Then you guess, rebuild, and try again. (seems to be common with Wii U homebrew, tho)
- VC injects use a completely different IOS, so almost everything had to be figured out twice. It also resets itself every time a game starts, which throws the driver out unless you catch it.
- There's barely any room. The VC driver has to fit in 36 KB, and it has less than 500 bytes left.
- Games load their own IOS, which throws the driver out. It has to be put back in every time, and every IOS version is a little different. Most of them should work now, but not all.

## What about my existing VC Injects with GamePad support?

You don't have to do anything.

Normally, turning on GamePad support means the GamePad is the only controller you can use. Pro2vWii replaces Nintendo's GamePad support with its own, so the GamePad is just another controller. Press any button on it to join, and your other controllers work next to it. The GamePad won't rumble (yet) though.

- **Injects without GamePad support:** your controllers work, the GamePad doesn't. Same as before.
- **Injects with a modified IOS (some GameCube/Nintendont ones):** if Pro2vWii doesn't recognize it, it leaves it alone and the inject runs like it always did.

If an inject acts weird, turn off "Controllers in Wii mode" in the plugin's settings and everything is back to Nintendo's version.


## Is there AI in the code

Yeah


I don't wanna sugarcoat it there just is 
