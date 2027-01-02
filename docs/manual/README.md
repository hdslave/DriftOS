# DriftOS User Manual

This book is a standalone introduction and reference for the TORAIZ SP-16. The first session builds a three-part beat. The later chapters cover the instrument, from recording a sample to arranging and rendering a mix. DriftOS Quest remains a separate interactive guide.

## Edit the book

Start with **docs/manual/Manual.md**. The PDF keeps one topic per page. Each level-one heading starts a chapter. Each level-two heading starts a page. Each level-three heading starts a section within that page. Leave a blank line between blocks.

Keep the ID in braces after each topic title. Use double square brackets around that ID for a cross-reference. The contents, bookmarks, page numbers and links are generated at build time. Edit the two index tables at the end of the manuscript as you add or move topics.

- Use bold type for the control you want readers to find. Use numbered lists for procedures and a Markdown quote for a tip.
- Each pipe-delimited row pairs a control or term with a description. Use a space on each side of the dividing pipe.
- Give each screenshot an informative caption in its Markdown image text. The layout selects a full-width picture or a side caption according to the space available.
- A line beginning with @ selects a figure. **diagrams.py** draws the teaching figures. **cover.py** draws the pad artwork. The USB startup icon and plug-in list come from the included project resources.

## Build and check the PDF

In the source archive, open the top folder containing **docs**, **resources** and **tools**. In a full checkout, use the repository root. Keep this structure intact when moving the book. Use Python 3 with ReportLab and Pillow to build the PDF. The optional verification step also uses pypdf.

```sh
python3 -m pip install reportlab Pillow pypdf
python3 docs/manual/layout.py
python3 docs/manual/verify.py
```

The result is **deliverables/manual/DriftOS User Manual.pdf**. You can also give each script the same alternate output path. The verified combination for this edition was ReportLab 4.4.10, Pillow 13.0.0 and pypdf 6.21.4.

The layout stops when it cannot fit a page within its type and margin limits. Shorten the text or split the topic, then check both the contents and index. Verification checks the titles, revision, internal link destinations, index coverage, image hashes and exact image pixels. Inspect a rendered proof for visual changes. Web link checks cover address format only.

## Prepare a new edition

**REVISION** identifies the release source revision. Check the controls, bundle roster, boot icon, build links and version labels in the manuscript and cover when advancing the snapshot. Retake the screenshots in **SP-16 CLASSIC** and refresh **images.sha256** after checking the captures.

Of the 22 screenshots, 17 come from main at `0c5ecb8e`, in a Linux ARM64 headless build running the software renderer at 1280 × 768 with the SP-16 CLASSIC theme. That build was changed only to give it this screen size and to let a script tap the screen, press the buttons and turn the knobs. The application's screenshot command supplied the original frames. For **drummachine.png**, **generate.png** and **melody.png**, a small program drew the application's own screen with the same renderer, size and theme. The **browse-track3.png** example uses the Classic sample browser at `758f3dcf7` with example rows and a preview in progress. The **midi-xy.png** example uses the same software renderer and Classic theme at 800 × 480 with a simulated touch on the track pad. The PNG files preserve their pixels. The examples use generated test sounds. The cover and teaching diagrams are illustrations.

The book, artwork and source files use the project licence in **LICENSE**. See **resources/fonts/INTER-LICENSE.txt**, **resources/fonts/NUNITO-LICENSE.txt** and **resources/fonts/JETBRAINSMONO-LICENSE.txt** for the font notices.
