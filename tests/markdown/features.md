---
title: Every feature the preview draws
---

# Markdown preview

A paragraph with **bold**, *italic*, ***both***, ~~struck~~, `inline code`, a [link](https://example.com "Example"),
an autolink https://github.com/handforth, an e-mail address someone@example.com, and an emoji code :rocket:.
A hard break ends this line\
and this one goes on. Entities: &copy; &rarr; &#x1F600; and escapes: \*not emphasis\*.

## Lists

- First item
- Second item with a nested list:
  1. One
  2. Two
     - Deeper
- [ ] A task to do
- [x] A task done

3. An ordered list starting at three
4. Four

A loose list:

- First paragraph

  Second paragraph in the same item.

- Another item

### Block quotes and alerts

> A block quote with *emphasis*.
>
> > And a quote inside it.

> [!NOTE]
> Useful information the reader should know.

> [!TIP]
> Helpful advice for doing things better.

> [!IMPORTANT]
> Key information users need to know.

> [!WARNING]
> Urgent info that needs immediate attention.

> [!CAUTION]
> Advises about risks or negative outcomes.

#### Code

```rust
fn main() {
    let entries = [Entry::new("first", 8, true)];
    println!("{} entries", entries.len()); // a comment
}
```

    indented code block
    second line

```
A fence without a language, and a very long line that goes past the width of the preview so it has to scroll sideways on its own.
```

##### Tables

| Left | Center | Right |
|:-----|:------:|------:|
| one | two | three |
| `code` | **bold** | [link](#lists) |
| a longer cell that wraps when the preview is narrow | b | c |

###### Other things

Above a rule.

---

Footnotes, referred to here[^first] and here[^second].

[^first]: The first footnote.
[^second]: The second, with `code`.

Images: ![a local image that isn't there](missing.png) and ![a badge](https://img.shields.io/badge/build-passing-green.svg).

<p align="center">
  <b>Centered HTML</b> with a<br>break.
</p>

<details>
<summary>Click to open</summary>

Hidden text.

</details>

Setext heading
==============

The end.
