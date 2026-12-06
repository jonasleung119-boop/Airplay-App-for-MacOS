#!/usr/bin/env swift
import AppKit
import CoreGraphics
import Foundation
import QuartzCore

guard CommandLine.arguments.count >= 2 else {
    fputs("Usage: generate-icon.swift <output-1024-png>\n", stderr)
    exit(1)
}

let outputPath = CommandLine.arguments[1]
let size = 1024
let width = size
let height = size

let colorSpace = CGColorSpaceCreateDeviceRGB()
guard let ctx = CGContext(
    data: nil,
    width: width,
    height: height,
    bitsPerComponent: 8,
    bytesPerRow: width * 4,
    space: colorSpace,
    bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue
) else {
    fputs("Failed to create CGContext\n", stderr)
    exit(1)
}

// Clear transparent canvas
ctx.clear(CGRect(x: 0, y: 0, width: width, height: height))

func makeContinuousRoundedRectPath(_ rect: CGRect, radius: CGFloat) -> CGPath {
    let layer = CALayer()
    layer.bounds = rect
    layer.cornerRadius = radius
    layer.cornerCurve = .continuous
    // Approximate Apple continuous squircle via cubic superellipse path when CGPath doesn't expose CALayer path directly:
    // Use superellipse-tuned rounded rect path for crisp continuous corners.
    let path = CGMutablePath()
    let minX = rect.minX, maxX = rect.maxX
    let minY = rect.minY, maxY = rect.maxY
    let r = min(radius, min(rect.width, rect.height) * 0.5)
    let k: CGFloat = 0.55228475
    let ext = r * 1.06
    let c = r * 0.48

    path.move(to: CGPoint(x: minX + ext, y: minY))
    path.addLine(to: CGPoint(x: maxX - ext, y: minY))
    path.addCurve(
        to: CGPoint(x: maxX, y: minY + ext),
        control1: CGPoint(x: maxX - c * k, y: minY),
        control2: CGPoint(x: maxX, y: minY + c * k)
    )
    path.addLine(to: CGPoint(x: maxX, y: maxY - ext))
    path.addCurve(
        to: CGPoint(x: maxX - ext, y: maxY),
        control1: CGPoint(x: maxX, y: maxY - c * k),
        control2: CGPoint(x: maxX - c * k, y: maxY)
    )
    path.addLine(to: CGPoint(x: minX + ext, y: maxY))
    path.addCurve(
        to: CGPoint(x: minX, y: maxY - ext),
        control1: CGPoint(x: minX + c * k, y: maxY),
        control2: CGPoint(x: minX, y: maxY - c * k)
    )
    path.addLine(to: CGPoint(x: minX, y: minY + ext))
    path.addCurve(
        to: CGPoint(x: minX + ext, y: minY),
        control1: CGPoint(x: minX, y: minY + c * k),
        control2: CGPoint(x: minX + c * k, y: minY)
    )
    path.closeSubpath()
    return path
}

// 1. Base macOS icon squircle (824x824 centered in 1024x1024)
let iconRect = CGRect(x: 100, y: 100, width: 824, height: 824)
let squircleRadius: CGFloat = 185
let squirclePath = makeContinuousRoundedRectPath(iconRect, radius: squircleRadius)

// Outer shadow
ctx.saveGState()
ctx.setShadow(
    offset: CGSize(width: 0, height: -18),
    blur: 34,
    color: CGColor(red: 0, green: 0, blue: 0, alpha: 0.48)
)
ctx.addPath(squirclePath)
ctx.setFillColor(CGColor(red: 0.05, green: 0.08, blue: 0.16, alpha: 1))
ctx.fillPath()
ctx.restoreGState()

// Clip to squircle for background & interior
ctx.saveGState()
ctx.addPath(squirclePath)
ctx.clip()

// Deep obsidian-to-midnight-indigo gradient
let bgColors = [
    CGColor(red: 0.07, green: 0.11, blue: 0.23, alpha: 1.0),
    CGColor(red: 0.04, green: 0.06, blue: 0.14, alpha: 1.0),
    CGColor(red: 0.02, green: 0.03, blue: 0.09, alpha: 1.0)
] as CFArray
if let bgGrad = CGGradient(colorsSpace: colorSpace, colors: bgColors, locations: [0.0, 0.55, 1.0]) {
    ctx.drawLinearGradient(
        bgGrad,
        start: CGPoint(x: iconRect.minX, y: iconRect.maxY),
        end: CGPoint(x: iconRect.maxX, y: iconRect.minY),
        options: []
    )
}

// Radial electric blue/cyan ambient glow
let glowColors = [
    CGColor(red: 0.10, green: 0.56, blue: 1.00, alpha: 0.36),
    CGColor(red: 0.10, green: 0.40, blue: 0.95, alpha: 0.14),
    CGColor(red: 0.05, green: 0.12, blue: 0.35, alpha: 0.0)
] as CFArray
if let glowGrad = CGGradient(colorsSpace: colorSpace, colors: glowColors, locations: [0.0, 0.5, 1.0]) {
    ctx.drawRadialGradient(
        glowGrad,
        startCenter: CGPoint(x: 512, y: 520),
        startRadius: 20,
        endCenter: CGPoint(x: 512, y: 520),
        endRadius: 420,
        options: []
    )
}

// 2. Back Tabbed Window Card (peeking behind at top-right)
let backCardRect = CGRect(x: 252, y: 300, width: 556, height: 435)
let backCardPath = CGPath(roundedRect: backCardRect, cornerWidth: 52, cornerHeight: 52, transform: nil)
ctx.saveGState()
ctx.addPath(backCardPath)
ctx.setFillColor(CGColor(red: 0.13, green: 0.21, blue: 0.39, alpha: 0.72))
ctx.fillPath()
ctx.addPath(backCardPath)
ctx.setStrokeColor(CGColor(red: 0.55, green: 0.78, blue: 1.0, alpha: 0.24))
ctx.setLineWidth(3)
ctx.strokePath()
ctx.restoreGState()

// 3. Front Tabbed Window Card
let frontCardRect = CGRect(x: 214, y: 252, width: 575, height: 440)
let frontCardPath = CGPath(roundedRect: frontCardRect, cornerWidth: 54, cornerHeight: 54, transform: nil)

ctx.saveGState()
ctx.setShadow(
    offset: CGSize(width: 0, height: -18),
    blur: 32,
    color: CGColor(red: 0, green: 0.04, blue: 0.15, alpha: 0.65)
)
ctx.addPath(frontCardPath)
ctx.setFillColor(CGColor(red: 0.07, green: 0.11, blue: 0.22, alpha: 0.96))
ctx.fillPath()
ctx.restoreGState()

ctx.saveGState()
ctx.addPath(frontCardPath)
ctx.clip()

let cardColors = [
    CGColor(red: 0.12, green: 0.19, blue: 0.35, alpha: 0.96),
    CGColor(red: 0.06, green: 0.09, blue: 0.19, alpha: 0.98)
] as CFArray
if let cardGrad = CGGradient(colorsSpace: colorSpace, colors: cardColors, locations: [0.0, 1.0]) {
    ctx.drawLinearGradient(
        cardGrad,
        start: CGPoint(x: frontCardRect.midX, y: frontCardRect.maxY),
        end: CGPoint(x: frontCardRect.midX, y: frontCardRect.minY),
        options: []
    )
}

// Tab Bar strip at top of front window card
let tabBarHeight: CGFloat = 76
let tabBarRect = CGRect(
    x: frontCardRect.minX,
    y: frontCardRect.maxY - tabBarHeight,
    width: frontCardRect.width,
    height: tabBarHeight
)
ctx.setFillColor(CGColor(red: 0.16, green: 0.25, blue: 0.44, alpha: 0.65))
ctx.fill(tabBarRect)

// Divider under tab bar
ctx.setFillColor(CGColor(red: 0.45, green: 0.78, blue: 1.0, alpha: 0.22))
ctx.fill(CGRect(x: frontCardRect.minX, y: tabBarRect.minY, width: frontCardRect.width, height: 2))

// Window traffic light dots (left)
let dotY = tabBarRect.midY
let dotColors: [CGColor] = [
    CGColor(red: 1.0, green: 0.38, blue: 0.35, alpha: 0.95),
    CGColor(red: 1.0, green: 0.78, blue: 0.24, alpha: 0.95),
    CGColor(red: 0.18, green: 0.84, blue: 0.45, alpha: 0.95)
]
for (idx, dc) in dotColors.enumerated() {
    let cx = frontCardRect.minX + 40 + CGFloat(idx) * 26
    ctx.setFillColor(dc)
    ctx.fillEllipse(in: CGRect(x: cx - 7.5, y: dotY - 7.5, width: 15, height: 15))
}

// Active Tab pill & Secondary Tab pill in Tab Bar
let activeTabRect = CGRect(x: frontCardRect.minX + 132, y: tabBarRect.minY + 12, width: 196, height: 50)
let activeTabPath = CGPath(roundedRect: activeTabRect, cornerWidth: 16, cornerHeight: 16, transform: nil)
let tabGradColors = [
    CGColor(red: 0.18, green: 0.67, blue: 1.0, alpha: 0.95),
    CGColor(red: 0.12, green: 0.46, blue: 0.98, alpha: 0.95)
] as CFArray
ctx.saveGState()
ctx.addPath(activeTabPath)
ctx.clip()
if let tabGrad = CGGradient(colorsSpace: colorSpace, colors: tabGradColors, locations: [0.0, 1.0]) {
    ctx.drawLinearGradient(
        tabGrad,
        start: CGPoint(x: activeTabRect.minX, y: activeTabRect.maxY),
        end: CGPoint(x: activeTabRect.maxX, y: activeTabRect.minY),
        options: []
    )
}
ctx.restoreGState()

// Small pill line inside active tab
ctx.setFillColor(CGColor(red: 1, green: 1, blue: 1, alpha: 0.88))
let pill1 = CGPath(roundedRect: CGRect(x: activeTabRect.minX + 24, y: activeTabRect.midY - 5, width: 112, height: 10), cornerWidth: 5, cornerHeight: 5, transform: nil)
ctx.addPath(pill1)
ctx.fillPath()

// Inactive second tab pill
let secondTabRect = CGRect(x: activeTabRect.maxX + 14, y: tabBarRect.minY + 14, width: 168, height: 46)
let secondTabPath = CGPath(roundedRect: secondTabRect, cornerWidth: 14, cornerHeight: 14, transform: nil)
ctx.setFillColor(CGColor(red: 1, green: 1, blue: 1, alpha: 0.11))
ctx.addPath(secondTabPath)
ctx.fillPath()

ctx.setFillColor(CGColor(red: 1, green: 1, blue: 1, alpha: 0.38))
let pill2 = CGPath(roundedRect: CGRect(x: secondTabRect.minX + 22, y: secondTabRect.midY - 4.5, width: 88, height: 9), cornerWidth: 4.5, cornerHeight: 4.5, transform: nil)
ctx.addPath(pill2)
ctx.fillPath()

ctx.restoreGState()

// Front card crisp rim stroke
ctx.saveGState()
ctx.addPath(frontCardPath)
ctx.setStrokeColor(CGColor(red: 0.42, green: 0.78, blue: 1.0, alpha: 0.42))
ctx.setLineWidth(3.5)
ctx.strokePath()
ctx.restoreGState()

// 4. Luminous AirPlay Symbol centered inside the front window body
let symbolCenter = CGPoint(x: frontCardRect.midX, y: frontCardRect.minY + (frontCardRect.height - tabBarHeight) * 0.56)

// Concentric AirPlay arcs (opening at bottom ~100 degrees, from -40 deg to 220 deg)
let startAngle = CGFloat(-42.0 * Double.pi / 180.0)
let endAngle = CGFloat(222.0 * Double.pi / 180.0)
let radii: [(r: CGFloat, lw: CGFloat, alpha: CGFloat)] = [
    (128, 22, 0.96),
    (84, 21, 0.98),
    (40, 19, 1.00)
]

for item in radii {
    ctx.saveGState()
    ctx.setShadow(
        offset: .zero,
        blur: 18,
        color: CGColor(red: 0.18, green: 0.75, blue: 1.0, alpha: 0.65)
    )
    ctx.setLineCap(.round)
    ctx.setLineWidth(item.lw)
    ctx.setStrokeColor(CGColor(red: 0.30, green: 0.80, blue: 1.0, alpha: item.alpha))
    ctx.addArc(center: symbolCenter, radius: item.r, startAngle: startAngle, endAngle: endAngle, clockwise: false)
    ctx.strokePath()
    ctx.restoreGState()
}

// Solid upward AirPlay triangle with rounded corners
let triTop = CGPoint(x: symbolCenter.x, y: symbolCenter.y - 26)
let triLeft = CGPoint(x: symbolCenter.x - 94, y: symbolCenter.y - 122)
let triRight = CGPoint(x: symbolCenter.x + 94, y: symbolCenter.y - 122)

let triPath = CGMutablePath()
let cornerR: CGFloat = 14
// Rounded triangle helper
let pts = [triTop, triRight, triLeft]
for idx in 0..<3 {
    let curr = pts[idx]
    let prev = pts[(idx + 2) % 3]
    let next = pts[(idx + 1) % 3]
    let v1 = CGPoint(x: prev.x - curr.x, y: prev.y - curr.y)
    let v2 = CGPoint(x: next.x - curr.x, y: next.y - curr.y)
    let len1 = hypot(v1.x, v1.y)
    let len2 = hypot(v2.x, v2.y)
    let p1 = CGPoint(x: curr.x + v1.x / len1 * cornerR, y: curr.y + v1.y / len1 * cornerR)
    let p2 = CGPoint(x: curr.x + v2.x / len2 * cornerR, y: curr.y + v2.y / len2 * cornerR)
    if idx == 0 {
        triPath.move(to: p1)
    } else {
        triPath.addLine(to: p1)
    }
    triPath.addQuadCurve(to: p2, control: curr)
}
triPath.closeSubpath()

ctx.saveGState()
ctx.setShadow(
    offset: CGSize(width: 0, height: -6),
    blur: 18,
    color: CGColor(red: 0.15, green: 0.72, blue: 1.0, alpha: 0.65)
)
ctx.addPath(triPath)
ctx.setFillColor(CGColor(red: 1, green: 1, blue: 1, alpha: 0.98))
ctx.fillPath()
ctx.restoreGState()

// Subtle outer squircle glass rim highlight
ctx.restoreGState() // end squircle clip

ctx.saveGState()
ctx.addPath(squirclePath)
ctx.setStrokeColor(CGColor(red: 1, green: 1, blue: 1, alpha: 0.22))
ctx.setLineWidth(3)
ctx.strokePath()
ctx.restoreGState()

guard let cgImage = ctx.makeImage() else {
    fputs("Failed to create CGImage\n", stderr)
    exit(1)
}

let rep = NSBitmapImageRep(cgImage: cgImage)
guard let pngData = rep.representation(using: .png, properties: [:]) else {
    fputs("Failed to encode PNG\n", stderr)
    exit(1)
}

do {
    try pngData.write(to: URL(fileURLWithPath: outputPath))
    print("Generated icon PNG at \(outputPath)")
} catch {
    fputs("Failed to write PNG: \(error)\n", stderr)
    exit(1)
}
