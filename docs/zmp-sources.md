# SAS.Planet sources (.zmp)

Chart Grabber reads `.zmp` sources. SAS.Planet, a free Windows chart program, defines this format. A `.zmp` is a folder of plain text files. A `.zmp` zip file also works.

## Get sources

The SAS.Planet community keeps a collection of `.zmp` sources. It is a [git repository](http://parasite.kicks-ass.org:3000/sasgis/maps) with a readme in Russian. You can also download it as one [zip archive](http://parasite.kicks-ass.org:3000/sasgis/maps/archive/master.zip). We do not run, check or endorse this collection.

## Check a source

Check each source before you copy it.

1. Open the `params.txt` file in the `.zmp` folder. Read the server address and the headers.
2. If the folder has a `GetUrlScript.txt` file, open it also.
3. Do not use the source if you cannot see where the requests go.

A script only builds the tile address. It cannot read or write your files, and Chart Grabber stops it after 5 seconds. The address can point to any server. If `params.txt` contains `IsUseDownloaderInScript=1`, the script can also send its own web requests.

## Install a source

1. Unpack the collection.
2. In OpenCPN, open the Chart Grabber settings and find **Chart sources**.
3. Press **Open folder**.
4. Copy the `.zmp` folders that you want into this folder. Do not copy the whole collection. Most of it is road, city and mobile-network layers.

The default folder is `Charts/Chart sources` in your home folder. The plugin reads sub-folders also.

## Use a source

1. Open the New chart dialog.
2. Press **More sources...**. The list shows every chart source, with yours after the bundled ones.
3. Pick the source and download a small area first.

## Limits

- Each tile server has its own terms of use. You must read and follow them. Chart Grabber gives no right to any tiles.
- Some sources need a key, or are not for navigation. This is also true for the bundled charts.
- A source for a newer SAS.Planet can fail. Chart Grabber refuses sources that crop or cut tiles.
