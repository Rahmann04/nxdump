package com.nxdump.core;

import java.util.ArrayList;
import java.util.Collections;
import java.util.Comparator;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/**
 * Builds a navigable file/folder tree from the relative file paths exposed by RomFS, ExeFS or NUP.
 *
 * Folder sizes and item counts are calculated from descendant files. Empty folders cannot be represented
 * when the underlying format/parser exposes files only.
 */
public final class FileTree {
    private FileTree() {}

    /** A file supplied by a container parser. Its path is relative to the game root and includes romfs/ or exefs/. */
    public static final class FileEntry {
        public final String path;
        public final long size;
        /** Optional random-access source for streaming this file while its container remains open. */
        public final Source source;
        public final long offset;

        public FileEntry(String path, long size) { this(path, size, null, 0); }

        public FileEntry(String path, long size, Source source, long offset) {
            if (path == null || size < 0 || offset < 0) throw new IllegalArgumentException("Invalid file entry");
            this.path = path;
            this.size = size;
            this.source = source;
            this.offset = offset;
        }
    }

    /** Immutable explorer row. Directories are sorted before files. */
    public static final class Node {
        public final String name;
        /** Path relative to the combined explorer root; empty for the root node. */
        public final String path;
        public final boolean directory;
        /** File size for a file, or recursive total size for a directory. */
        public final long size;
        /** Recursive descendant counts for a directory; 0 for a file. */
        public final int fileCount;
        public final int folderCount;
        public final List<Node> children;

        private Node(String name, String path, boolean directory, long size,
                     int fileCount, int folderCount, List<Node> children) {
            this.name = name;
            this.path = path;
            this.directory = directory;
            this.size = size;
            this.fileCount = fileCount;
            this.folderCount = folderCount;
            this.children = Collections.unmodifiableList(children);
        }
    }

    private static final class MutableNode {
        final String name;
        final String path;
        final Map<String, MutableNode> children = new LinkedHashMap<>();
        boolean directory;
        boolean fileAdded;
        long size;

        MutableNode(String name, String path, boolean directory) {
            this.name = name;
            this.path = path;
            this.directory = directory;
        }
    }

    /** Creates a root node and rejects unsafe paths, duplicate files and file/directory collisions. */
    public static Node build(List<FileEntry> files) {
        MutableNode root = new MutableNode("", "", true);
        for (FileEntry file : files) {
            String[] parts = file.path.split("/", -1);
            if (parts.length == 0) throw new IllegalArgumentException("Empty file path");
            MutableNode parent = root;
            StringBuilder path = new StringBuilder();
            for (int i = 0; i < parts.length; i++) {
                String part = parts[i];
                if (part.isEmpty() || part.equals(".") || part.equals("..")
                        || part.contains("\\") || part.indexOf((char) 0) >= 0) {
                    throw new IllegalArgumentException("Unsafe path: " + file.path);
                }
                if (path.length() > 0) path.append('/');
                path.append(part);
                boolean isFile = i == parts.length - 1;
                MutableNode child = parent.children.get(part);
                if (child == null) {
                    child = new MutableNode(part, path.toString(), !isFile);
                    parent.children.put(part, child);
                } else if (isFile && child.directory || !isFile && !child.directory) {
                    throw new IllegalArgumentException("File/directory path collision: " + file.path);
                } else if (isFile && child.fileAdded) {
                    throw new IllegalArgumentException("Duplicate file path: " + file.path);
                }
                if (isFile) { child.size = file.size; child.fileAdded = true; }
                parent = child;
            }
        }
        return freeze(root);
    }

    private static Node freeze(MutableNode source) {
        List<Node> children = new ArrayList<>();
        long size = source.directory ? 0 : source.size;
        int files = 0;
        int folders = 0;
        for (MutableNode child : source.children.values()) {
            Node node = freeze(child);
            children.add(node);
            size += node.size;
            if (node.directory) {
                folders += 1 + node.folderCount;
                files += node.fileCount;
            } else {
                files++;
            }
        }
        children.sort(Comparator
                .comparing((Node n) -> !n.directory)
                .thenComparing(n -> n.name.toLowerCase(java.util.Locale.ROOT))
                .thenComparing(n -> n.name));
        return new Node(source.name, source.path, source.directory, size, files, folders, children);
    }

    /** Returns whether a file belongs to a selected path (the path itself or a descendant). */
    public static boolean isSelected(String filePath, List<String> selectedPaths) {
        if (filePath == null || selectedPaths == null) return false;
        for (String selected : selectedPaths) {
            if (selected == null || selected.isEmpty()) continue;
            if (filePath.equals(selected) || filePath.startsWith(selected + "/")) return true;
        }
        return false;
    }
}
