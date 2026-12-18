// TAO's drawn cat (SVG for Ui::Svg). The cat photos are assets/cat-peek.png and cat-hang.png (RCDATA 5, 6).
#pragma once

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
