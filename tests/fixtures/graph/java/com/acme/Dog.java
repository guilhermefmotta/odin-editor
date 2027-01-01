package com.acme;

import java.util.List;

public class Dog extends Animal implements Comparable<Dog> {
    public String sound() {
        return "woof";
    }

    public int compareTo(Dog other) {
        return sound().compareTo(other.sound());
    }

    public static Dog make() {
        return new Dog();
    }
}
