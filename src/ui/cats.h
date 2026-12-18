// TAO's cats (original drawings, SVG for Ui::Svg). Dark grey so they sit quietly on the black UI.
#pragma once

// Head of the cat whose body is the status pill: ears up, sleepy eyes. Drawn at the pill's left end.
inline const char* kCatHead = R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 56 52">
<path d="M6 34 C6 19 17 11 30 11 C43 11 52 19 52 33 C52 45 43 51 30 51 C17 51 6 46 6 34 Z" fill="#2a2a31"/>
<path d="M9 23 L11 2 L25 14 Z" fill="#2a2a31"/><path d="M35 13 L48 1 L51 23 Z" fill="#2a2a31"/>
<path d="M13 20 L14 8 L22 15 Z" fill="#3d3d47"/><path d="M38 14 L46 7 L48 20 Z" fill="#3d3d47"/>
<path d="M15 32 q5 4 10 0" fill="none" stroke="#a2a8b8" stroke-width="2.2" stroke-linecap="round"/>
<path d="M34 32 q5 4 10 0" fill="none" stroke="#a2a8b8" stroke-width="2.2" stroke-linecap="round"/>
<path d="M27 39 l2.5 2.5 l2.5 -2.5 z" fill="#c98b9a"/>
</svg>)";

// Its tail, curling up off the pill's right end.
inline const char* kCatTail = R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 48 48">
<path d="M2 36 C24 40 40 22 32 8 C28 1 19 4 23 12" fill="none" stroke="#2a2a31" stroke-width="8" stroke-linecap="round"/>
</svg>)";

// Lying on top of the clips card, batting at a clip with one paw (anchor: its paw tip at the bottom left).
inline const char* kCatOnCard = R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 240 120">
<path d="M40 72 C40 50 90 44 150 46 C190 48 210 58 212 72 Z" fill="#2a2a31"/>
<path d="M208 66 C232 70 236 96 222 112" fill="none" stroke="#2a2a31" stroke-width="10" stroke-linecap="round"/>
<circle cx="44" cy="50" r="24" fill="#2a2a31"/>
<path d="M24 36 L26 12 L42 28 Z" fill="#2a2a31"/><path d="M48 27 L62 10 L66 34 Z" fill="#2a2a31"/>
<path d="M28 33 L29 19 L38 27 Z" fill="#3d3d47"/><path d="M51 27 L60 17 L62 31 Z" fill="#3d3d47"/>
<ellipse cx="34" cy="50" rx="4" ry="5" fill="#e9ebf1"/><ellipse cx="52" cy="50" rx="4" ry="5" fill="#e9ebf1"/>
<circle cx="33" cy="52" r="2.2" fill="#000"/><circle cx="51" cy="52" r="2.2" fill="#000"/>
<path d="M41 58 l2 2 l2 -2 z" fill="#c98b9a"/>
<path d="M58 70 C40 86 20 96 6 104" fill="none" stroke="#2a2a31" stroke-width="13" stroke-linecap="round"/>
<circle cx="6" cy="104" r="9" fill="#34343c"/>
</svg>)";

// Peeking in from the right edge, pawing at the newest clip (anchor: its paw tip at the left).
inline const char* kCatPeek = R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 140 180">
<circle cx="80" cy="60" r="34" fill="#2a2a31"/>
<path d="M52 40 L52 6 L76 30 Z" fill="#2a2a31"/><path d="M86 28 L110 6 L112 42 Z" fill="#2a2a31"/>
<path d="M57 36 L57 16 L70 30 Z" fill="#3d3d47"/><path d="M90 29 L105 15 L106 36 Z" fill="#3d3d47"/>
<ellipse cx="66" cy="60" rx="5" ry="7" fill="#e9ebf1"/><ellipse cx="92" cy="60" rx="5" ry="7" fill="#e9ebf1"/>
<circle cx="64" cy="62" r="3" fill="#000"/><circle cx="90" cy="62" r="3" fill="#000"/>
<path d="M77 70 l3 3 l3 -3 z" fill="#c98b9a"/>
<rect x="46" y="88" width="80" height="92" rx="30" fill="#2a2a31"/>
<path d="M44 92 C30 96 16 96 6 92" fill="none" stroke="#2a2a31" stroke-width="14" stroke-linecap="round"/>
<circle cx="8" cy="92" r="9" fill="#34343c"/>
</svg>)";
